// mac/sidecar_mac.cpp - sidecar-mac: the Sidecar engine on an Apple Silicon Mac, as the Rytm MKII's Overbridge host
// (docs/macos-port.md, phase 1). Headless: a status line a second, Ctrl-C to stop.
//
//   sidecar-mac [--card DIR] [--seconds S] [--fifo FRAMES] [--reads N]
//   sidecar-mac --fake [--seconds S] [--trig AT:LEN:VOICE:NOTE]... [--all-off AT] [--out-wav F]
//
// With a Rytm: USB CONFIG = OVERBRIDGE, Elektron's Overbridge Engine quit, the Sidecar mods flashed (a stock Rytm
// streams audio but sends no trigs). --fake: no Rytm at all, a stand-in clock (fake_rytm.h); play it with --trig.
// The card (the Pi's SD card) is a folder: ~/Library/Application Support/Sidecar/card unless --card says otherwise.
#include <CoreFoundation/CoreFoundation.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <string>

#include "core.h"
#include "engine_mac.h"
#include "fake_rytm.h"
#include "midi_coremidi.h"
#include "ob_iokit.h"
#include "rt.h"
#include "spsc.h"

namespace {

volatile sig_atomic_t g_stop;
void on_sig(int) { g_stop = 1; }

bool mkdirs(const std::string& path) {   // mkdir -p
  for (size_t i = 1; i <= path.size(); ++i)
    if (i == path.size() || path[i] == '/') {
      std::string p = path.substr(0, i);
      if (mkdir(p.c_str(), 0755) != 0 && errno != EEXIST) return false;
    }
  return true;
}

// The core logs from the engine thread, which is real-time: a printf there is a blocking write to the terminal on
// every trig. So a line goes into a lock-free byte ring and main prints it; a full ring drops the line (counted).
// Without --verbose, the lines that come every second or every trig are left out.
Spsc<char, 1u << 16> g_log;
std::atomic<uint32_t> g_log_dropped{0};
bool g_verbose;

void log_sink(const char* line, int n) {
  if (n <= 0) return;
  if (!g_verbose && (strstr(line, "rui: 2B ") || strstr(line, "trig voice "))) return;
  bool nl = line[n - 1] == '\n';
  if ((uint32_t)n + 1 > (1u << 16) - g_log.size()) {   // one producer (the engine thread), so the room cannot shrink
    ++g_log_dropped;
    return;
  }
  for (int i = 0; i < n; ++i) g_log.push(line[i]);
  if (!nl) g_log.push('\n');
}

void log_drain() {
  static char buf[4096];
  static int n;
  char c;
  while (g_log.pop(&c)) {
    if (n < (int)sizeof buf - 1) buf[n++] = c;
    if (c == '\n') printf("[core] %.*s", n, buf), n = 0;
  }
}

// The real-time check: each of main's passes (20 a second) asks the scheduler whether the thread runs real-time now,
// and prints each change. A demotion (the kernel's real-time fail-safe) shows as "lost".
int g_usb_rt = -1, g_engine_rt = -1;
void watch_rt(const char* name, mach_port_t t, int* was, int64_t t0) {
  int now = mac::thread_running_rt(t);
  if (now < 0 || now == *was) return;
  if (*was >= 0 || !now)
    printf("rt: the %s thread %s real-time at %.2f s\n", name, now ? "is back to" : "LOST", (mac::now_us() - t0) / 1e6);
  *was = now;
}

// The flight recorder around a stall: one row per completion. "since" is the time from the previous completion;
// "queued" the reads still queued in IOKit when it was handled. Read it so: right after the stall (the row marked
// <<), a run of small "since" values with "queued" falling means the reads had completed while this thread was not
// running (our scheduling); normal "since" values (~146 us) with "queued" steady mean the reads were not completing
// (the USB stack or the controller, or the Rytm).
void print_stall(int64_t t0) {
  static mac::ObStall s;
  static uint32_t printed;
  uint32_t seen = 0;
  if (!mac::ob_take_stall(&s, &seen)) return;
  ++printed;
  const mac::ObRec& at = s.e[s.trigger];
  printf("usb: stall at %.3f s, %u us without a completion (stall %u of %u seen); the completions around it:\n",
         (at.at_us - t0) / 1e6, at.since_us, printed, seen);
  printf("usb:   %9s %7s %6s %6s %6s\n", "t (ms)", "since", "step", "queued", "cb us");
  for (int i = 0; i < s.n; ++i) {
    const mac::ObRec& e = s.e[i];
    printf("usb:   %+9.3f %7u %+6d %6u %6u%s\n", (e.at_us - at.at_us) / 1e3, e.since_us, e.step, e.queued, e.cb_us,
           i == s.trigger ? "  << the stall" : "");
  }
  // The Rytm's MIDI (the same USB device) in the same window: does a burst of SysEx line up with the stall?
  static mac::MidiArrival a[256];
  int64_t from = s.e[0].at_us, to = s.e[s.n - 1].at_us;
  int n = mac::midi_arrivals(from, to, a, 256);
  uint32_t bytes = 0, during = 0;
  for (int i = 0; i < n; ++i) bytes += a[i].bytes, during += a[i].at_us > at.at_us - at.since_us && a[i].at_us <= at.at_us;
  printf("usb: MIDI from the Rytm in that window (%.1f ms): %d packet lists, %u bytes; %u arrived during the stall\n",
         (to - from) / 1e3, n, bytes, during);
  if (n) {
    printf("usb:   MIDI at (ms, bytes):");
    for (int i = 0; i < n; ++i) printf(" %+.3f/%u", (a[i].at_us - at.at_us) / 1e3, a[i].bytes);
    printf("\n");
  }
}

int usage(const char* me) {
  fprintf(stderr,
          "usage: %s [--card DIR] [--seconds S] [--fifo FRAMES (256)] [--reads N (16)] [--verbose]\n"
          "       %s --fake [--seconds S] [--trig AT:LEN:VOICE:NOTE]... [--all-off AT] [--in-burst AT:CH] [--out-wav FILE]\n"
          "       both: [--cmd CMD]... (the Pi console's send / master FX commands at start, e.g. sendfx=1:halo)\n",
          me, me);
  return 2;
}

double peak_db(float a) { return a > 0 ? 20 * log10(a) : -99; }

}  // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  mac::EngineOpts o;
  bool fake = false;
  double seconds = 0;
  // 16 reads of a block (2.3 ms): the first hardware session met completion gaps of 1.7 ms, past 8 reads' 1.2 ms
  int reads = 16;
  std::string wav;
  double burst_at = -1;   // --in-burst AT:CH (fake only)
  int burst_ch = 2;
  const char* home = getenv("HOME");
  o.card = std::string(home ? home : ".") + "/Library/Application Support/Sidecar/card";
  for (int k = 1; k < argc; ++k) {
    std::string a = argv[k];
    auto next = [&]() -> const char* { return ++k < argc ? argv[k] : nullptr; };
    const char* v = nullptr;
    if (a == "--fake") fake = true;
    else if (a == "--verbose") g_verbose = true;
    else if (a == "--card" && (v = next())) o.card = v;
    else if (a == "--seconds" && (v = next())) seconds = atof(v);
    else if (a == "--fifo" && (v = next())) o.fifo_target = (uint32_t)atoi(v);
    else if (a == "--reads" && (v = next())) reads = atoi(v);
    else if (a == "--out-wav" && (v = next())) wav = v;
    else if (a == "--all-off" && (v = next())) o.all_off = atof(v);
    else if (a == "--cmd" && (v = next())) o.cmds.push_back(v);
    else if (a == "--in-burst" && (v = next())) {
      if (sscanf(v, "%lf:%d", &burst_at, &burst_ch) != 2 || burst_ch < 0 || burst_ch > 11) return usage(argv[0]);
    }
    else if (a == "--trig" && (v = next())) {
      mac::Trig t = {};
      if (sscanf(v, "%lf:%lf:%d:%d", &t.at, &t.len, &t.voice, &t.note) != 4 || t.voice < 0 || t.voice > 7)
        return usage(argv[0]);
      o.trigs.push_back(t);
    } else return usage(argv[0]);
  }
  if (o.fifo_target < 24 || o.fifo_target > 1024) return fprintf(stderr, "--fifo: 24..1024 frames\n"), 2;
  if (!wav.empty() && (!fake || seconds <= 0)) return fprintf(stderr, "--out-wav needs --fake and --seconds\n"), 2;
  for (const char* d : {"", "/Samples", "/.rytm"})
    if (!mkdirs(o.card + d)) return fprintf(stderr, "sidecar-mac: cannot make the card folder %s%s\n", o.card.c_str(), d), 1;

  signal(SIGINT, on_sig), signal(SIGTERM, on_sig);
  core::host_set_log_sink(log_sink);
  printf("sidecar-mac: card %s, FIFO target %u frames (%.1f ms), %s\n", o.card.c_str(), o.fifo_target,
         o.fifo_target / 48.0, fake ? "fake Rytm (no USB)" : "Rytm over USB");

  mac::MidiOut out;
  if (!fake) {
    if (!mac::midi_start()) fprintf(stderr, "sidecar-mac: CoreMIDI did not start: no SysEx to or from the Rytm\n");
    out.sysex = mac::midi_send_sysex;
    out.short_msg = mac::midi_send_short;
  }
  if (!mac::engine_start(o, out)) return 1;
  if (fake ? !mac::fake_start(wav, seconds, burst_at, burst_ch) : !mac::ob_start(reads)) return fprintf(stderr, "sidecar-mac: no transport thread\n"), 1;

  int64_t t0 = mac::now_us(), next = t0 + 1000000;
  uint64_t last_blocks = 0;
  int64_t last_t = t0;   // the rate is per the real interval: the lines come up to 50 ms late
  while (!g_stop && !mac::engine_restart_wanted()) {
    // the main thread's run loop: CoreMIDI's setup notifications (a replug) arrive on it
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    log_drain();
    if (!fake) {
      mac::midi_rescan_if_changed();
      mac::ObEvent ev;
      while (mac::ob_take_event(&ev))
        printf("usb: %s at %.3f s: counter step %+d frames (7 is normal), %u us after the previous completion\n",
               ev.step > 7 ? "GAP" : "LATE", (ev.at_us - t0) / 1e6, ev.step, ev.since_us);
      print_stall(t0);
      watch_rt("USB", mac::ob_thread_port(), &g_usb_rt, t0);
    }
    watch_rt("engine", mac::engine_thread_port(), &g_engine_rt, t0);
    int64_t t = mac::now_us();
    if (seconds > 0 && t - t0 >= (int64_t)(seconds * 1e6)) break;
    if (t < next) continue;
    while (next <= t) next += 1000000;
    double dt = (t - last_t) / 1e6;
    last_t = t;
    mac::EngineStats e = mac::engine_stats_take();
    char fifo[96];
    snprintf(fifo, sizeof fifo, "fifo min %u under %u  render max %u us pass max %u us",
             e.level_min == 0xFFFFFFFFu ? 0 : e.level_min, mac::g_out.Underflows(), e.render_max_us, e.pass_max_us);
    if (fake) {
      mac::FakeStats f = mac::fake_stats_take();
      float vp = 0;
      for (int c = 4; c < 12; ++c) vp = f.out_peak[c] > vp ? f.out_peak[c] : vp;
      printf("%4lld s  fake %5.0f blocks/s late %u (max %u us)  %s  voices peak %.1f dBFS\n", (long long)((t - t0) / 1000000),
             (f.blocks - last_blocks) / dt, f.late, f.max_late_us, fifo, peak_db(vp));
      last_blocks = f.blocks;
    } else {
      mac::ObStats s = mac::ob_stats_take();
      mac::MidiStats m = mac::midi_stats();
      if (!s.streaming) printf("%4lld s  usb: %s  midi: %s\n", (long long)((t - t0) / 1000000), s.state,
                               m.have_in && m.have_out ? m.in_name : "no Rytm port");
      else {
        float rp = 0, sp = 0;   // the Rytm's MAIN (IN 0/1), and its voice stems (IN 2..9: the send FX's input)
        for (int c = 0; c < 2; ++c) rp = s.in_peak[c] > rp ? s.in_peak[c] : rp;
        for (int c = 2; c < 10; ++c) sp = s.in_peak[c] > sp ? s.in_peak[c] : sp;
        printf("%4lld s  usb %5.0f blocks/s gaps %u late %u err %u/%u starved %u max gap %u us cb max %u us (write %u read %u)  %s  midi in "
               "%u out %u notes/cc %u hellos %u trigs %u  rytm main %.1f stems %.1f dBFS\n",
               (long long)((t - t0) / 1000000), (s.in_blocks - last_blocks) / dt, s.gaps, s.late, s.in_err,
               s.out_err, s.out_starved, s.max_gap_us, s.cb_max_us, s.write_max_us, s.read_max_us, fifo, e.sysex_in,
               m.sysex_out, e.channel_in, e.hellos, e.trigs, peak_db(rp), peak_db(sp));
        last_blocks = s.in_blocks;
      }
    }
    static bool said_rt;
    if (!said_rt) {
      said_rt = true;
      printf("sidecar-mac: engine thread %s; %s thread %s\n", e.rt, fake ? "fake Rytm" : "USB",
             fake ? mac::fake_stats_take().rt : mac::ob_stats_take().rt);
    }
  }

  bool restart = mac::engine_restart_wanted();
  if (fake) mac::fake_stop();
  else mac::ob_stop();
  mac::engine_stop();
  log_drain();
  if (g_log_dropped) printf("sidecar-mac: %u log lines dropped (the log ring was full)\n", (unsigned)g_log_dropped);
  mac::EngineStats e = mac::engine_stats_take();
  printf("sidecar-mac: stopped after %.1f s: %llu render blocks, %u underruns, %u SysEx in (%u dropped), %u out\n",
         (mac::now_us() - t0) / 1e6, (unsigned long long)e.blocks, mac::g_out.Underflows(), e.sysex_in, e.sysex_dropped,
         e.sysex_out);
  if (restart) {   // another box's state folder: start again, as the Pi restarts (sidecar_emu does the same)
    printf("sidecar-mac: restarting for another state folder\n");
    execv(argv[0], argv);
    perror("sidecar-mac: restart");
    return 1;
  }
  return 0;
}
