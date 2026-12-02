// mac/sidecar_mac.cpp - sidecar-mac: the Sidecar engine on an Apple Silicon Mac, as the Rytm MKII's Overbridge host
// (docs/macos-port.md). Headless: a status line a second, Ctrl-C to stop.
//
//   sidecar-mac [--card DIR] [--seconds S] [--fifo FRAMES] [--reads N]
//   sidecar-mac --fake [--seconds S] [--trig AT:LEN:VOICE:NOTE]... [--all-off AT] [--out-wav F]
//
// With a Rytm: USB CONFIG = OVERBRIDGE, Elektron's Overbridge Engine quit, the Sidecar mods flashed (a stock Rytm
// streams audio but sends no trigs). --fake: no Rytm at all, a stand-in clock (fake_rytm.h); play it with --trig.
// The card (the Pi's SD card) is a folder: ~/Library/Application Support/Sidecar/card unless --card says otherwise.
#include <CoreFoundation/CoreFoundation.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <os/lock.h>
#include <sys/file.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <string>
#include <vector>

#include "core.h"
#include "engine_mac.h"
#include "rec_mac.h"
#include "fake_rytm.h"
#include "midi_coremidi.h"
#include "ob_iokit.h"
#include "rt.h"
#include "bridge.h"   // pi/engine: going_down, save_flush, save_settled (the core 0 side of a power-off)
#include "pwrbtn.h"   // pi/engine: the power-off's drain (portable)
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
// A ring has one producer: the engine thread and the card thread have one each; any other thread (main, the USB
// thread, CoreMIDI's) logs rarely and shares a third behind a lock.
//
// What is printed: by default only what needs attention (the core's own log has no levels, so a line is kept when it
// reads like a problem: kWarnWords); with --verbose, everything, the per-second status line and the stall tables too.
typedef Spsc<char, 1u << 16> LogRing;
LogRing g_log;         // the engine thread's lines
LogRing g_log_card;    // the card thread's (the recorder: rec_mac.h)
LogRing g_log_other;   // the other threads', one at a time (g_log_lock)
os_unfair_lock g_log_lock = OS_UNFAIR_LOCK_INIT;
std::atomic<uint32_t> g_log_dropped{0};
bool g_verbose;

bool reads_like_a_problem(const char* line, int n) {
  static const char* const kWarnWords[] = {"error", "fail",  "could not", "cannot", "can't",   "fault",   "warning",
                                           "lost",  "refus", "missing",   "overrun", "underrun", "dropped", "timed out",
                                           "timeout", "corrupt", "bad ", "full", "too long", "!"};
  char b[512];
  int k = n < (int)sizeof b - 1 ? n : (int)sizeof b - 1;
  for (int i = 0; i < k; ++i) b[i] = (char)tolower((unsigned char)line[i]);
  b[k] = 0;
  // A word counts only at a word's start ("_default" is not a fault); "!" (a !NAME: a missing machine) anywhere.
  for (const char* w : kWarnWords)
    for (const char* p = strstr(b, w); p; p = strstr(p + 1, w))
      if (w[0] == '!' || p == b || !isalnum((unsigned char)p[-1])) return true;
  return false;
}

void log_sink(const char* line, int n) {
  if (n <= 0) return;
  if (!g_verbose && !reads_like_a_problem(line, n)) return;
  bool nl = line[n - 1] == '\n';
  bool card = mac::on_rec_thread(), engine = !card && mac::on_engine_thread();
  LogRing& r = card ? g_log_card : engine ? g_log : g_log_other;
  if (!card && !engine) os_unfair_lock_lock(&g_log_lock);
  if ((uint32_t)n + 1 > (1u << 16) - r.size()) ++g_log_dropped;   // one producer a ring, so the room cannot shrink
  else {
    for (int i = 0; i < n; ++i) r.push(line[i]);
    if (!nl) r.push('\n');
  }
  if (!card && !engine) os_unfair_lock_unlock(&g_log_lock);
}

void log_drain_ring(LogRing& r, char* buf, int* n) {
  char c;
  while (r.pop(&c)) {
    if (*n < 4095) buf[(*n)++] = c;
    if (c == '\n') printf("[core] %.*s", *n, buf), *n = 0;
  }
}
void log_drain() {
  static char a[4096], b[4096], c[4096];
  static int na, nb, nc;
  log_drain_ring(g_log, a, &na);
  log_drain_ring(g_log_card, b, &nb);
  log_drain_ring(g_log_other, c, &nc);
}

// The real-time check: each of main's passes (20 a second) asks the scheduler whether the thread runs real-time now,
// and prints each change. A demotion (the kernel's real-time fail-safe) shows as "lost".
int g_usb_rt = -1, g_engine_rt = -1;
void watch_rt(const char* name, mach_port_t t, int* was, int64_t t0) {
  int now = mac::thread_running_rt(t);
  if (now < 0 || now == *was) return;
  if (*was >= 0 || !now)
    printf("rt: %sthe %s thread %s real-time at %.2f s\n", now ? "" : "warning: ", name, now ? "is back to" : "LOST",
           (mac::now_us() - t0) / 1e6);
  *was = now;
}

// The flight recorder around a stall: one row per completion. "since" is the time from the previous completion;
// "queued" the reads still queued in IOKit when it was handled. Read it so: right after the stall (the row marked
// <<), a run of small "since" values with "queued" falling means the reads had completed while this thread was not
// running (our scheduling); normal "since" values (~146 us) with "queued" steady mean the reads were not completing
// (the USB stack or the controller, or the Rytm).
void print_stall(int64_t t0) {
  static mac::ObStall s;
  uint32_t seen = 0;
  if (!mac::ob_take_stall(&s, &seen)) return;
  const mac::ObRec& at = s.e[s.trigger];
  uint32_t before_cb = s.trigger > 0 ? s.e[s.trigger - 1].cb_us : 0;   // a slow handler just before is the likely cause
  char cause[96] = "";
  if (before_cb > 500) snprintf(cause, sizeof cause, ", right after a completion that took %u us to handle", before_cb);
  printf("usb: warning: stall at %.3f s, %u us without a completion%s (stall %u)%s\n", (at.at_us - t0) / 1e6,
         at.since_us, cause, seen, g_verbose ? "; the completions around it:" : "");
  if (!g_verbose) return;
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
          "usage: %s [--card DIR] [--seconds S] [--fifo FRAMES (96)] [--reads N (16)] [--verbose]\n"
          "       %s --fake [--seconds S] [--trig AT:LEN:VOICE:NOTE]... [--all-off AT] [--in-burst AT:CH] [--sysex AT:HEX]... [--out-wav FILE]\n"
          "       both: [--cmd CMD]... (the Pi console's send / master FX and rec= / play= commands at start, e.g. sendfx=1:halo)\n"
          "             [--verbose] (a status line a second, every core log line, the stall tables; else warnings only)\n",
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
  // --sysex AT:HEX (fake only): bytes "from the Rytm" at AT seconds, into the same queue CoreMIDI fills (midi_bytes_in),
  // so a test drives the engine through the Rytm's own messages (sim/protocol.py): a report, a trig, a note-off
  struct TimedMidi {
    double at;
    std::vector<uint8_t> bytes;
    bool sent;
  };
  std::vector<TimedMidi> sysex;
  int burst_ch = 2;
  const char* home = getenv("HOME");
  o.card = std::string(home ? home : ".") + "/Library/Application Support/Sidecar/card";
  for (int k = 1; k < argc; ++k) {
    std::string a = argv[k];
    auto next = [&]() -> const char* { return ++k < argc ? argv[k] : nullptr; };
    const char* v = nullptr;
    if (a == "--fake") fake = true;
    else if (a == "--verbose") g_verbose = o.verbose = true;
    else if (a == "--card" && (v = next())) o.card = v;
    else if (a == "--seconds" && (v = next())) seconds = atof(v);
    else if (a == "--fifo" && (v = next())) o.fifo_target = (uint32_t)atoi(v);
    else if (a == "--reads" && (v = next())) reads = atoi(v);
    else if (a == "--out-wav" && (v = next())) wav = v;
    else if (a == "--all-off" && (v = next())) o.all_off = atof(v);
    else if (a == "--cmd" && (v = next())) o.cmds.push_back(v);
    else if (a == "--sysex" && (v = next())) {
      TimedMidi m = {};
      const char* h = strchr(v, ':');
      if (!h || sscanf(v, "%lf", &m.at) != 1) return usage(argv[0]);
      for (++h; *h;) {
        if (*h == ' ') { ++h; continue; }
        unsigned x;
        if (sscanf(h, "%2x", &x) != 1 || !isxdigit((unsigned char)h[1])) return usage(argv[0]);
        m.bytes.push_back((uint8_t)x), h += 2;
      }
      if (m.bytes.empty()) return usage(argv[0]);
      sysex.push_back(m);
    }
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
  if (!sysex.empty() && !fake) return fprintf(stderr, "--sysex needs --fake (with a Rytm, its own MIDI comes in)\n"), 2;
  if (!wav.empty() && (!fake || seconds <= 0)) return fprintf(stderr, "--out-wav needs --fake and --seconds\n"), 2;
  for (const char* d : {"", "/Samples", "/.rytm"})
    if (!mkdirs(o.card + d)) return fprintf(stderr, "sidecar-mac: cannot make the card folder %s%s\n", o.card.c_str(), d), 1;

  // One copy at a time with the Rytm: a second one cannot get the Overbridge interfaces, but it would still talk to the
  // Rytm over the shared MIDI port (a hello, the remote pages) and disturb the running one. The lock goes with the
  // process: the kernel releases a flock when its last descriptor closes, so a crash or kill -9 leaves no stale lock
  // (the file stays; nothing reads it). O_CLOEXEC: the restart below (execv) must not carry the locked descriptor into
  // the new program, which would then find its own lock taken and refuse to start. --fake touches neither USB nor MIDI,
  // so test runs need no lock.
  if (!fake) {
    const char* tmp = getenv("TMPDIR");
    std::string lock = std::string(tmp && *tmp ? tmp : "/tmp/") + "/sidecar-mac.lock";
    int fd = open(lock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) != 0) {
      fprintf(stderr, "sidecar-mac: another sidecar-mac is running with the Rytm; stop it first (or use --fake)\n");
      return 1;
    }
  }
  signal(SIGINT, on_sig), signal(SIGTERM, on_sig);
  core::host_set_log_sink(log_sink);
  printf("sidecar-mac: card %s, FIFO target %u frames (%.1f ms), %s\n", o.card.c_str(), o.fifo_target,
         o.fifo_target / 48.0, fake ? "fake Rytm (no USB)" : "Rytm over USB");

  mac::MidiOut out;
  if (!fake) {
    if (!mac::midi_start()) fprintf(stderr, "sidecar-mac: CoreMIDI did not start: no SysEx to or from the Rytm\n");
    out.sysex = mac::midi_send_sysex;
    out.short_msg = mac::midi_send_short;
    out.link = mac::midi_link;
  }
  // The core's Mac platform (core/host/platform_host.cpp) takes its memory sizes from these variables, and its
  // defaults are the test suite's (no sample RAM: DSP SAMPLE would only stream). Set the Pi's defaults
  // (pi/engine/platform_pi.cpp: sampleram=256, msampram=512, poolram=1024 on a 2 or 4 GB board) unless already set.
  // malloc'ed, so pages are only taken as samples load.
  setenv("CORE_SAMPLE_RAM_MB", "256", 0);
  setenv("CORE_MSAMP_RAM_MB", "512", 0);
  setenv("CORE_POOL_RAM_MB", "1024", 0);
  o.log_sink = log_sink;
  if (!mac::engine_start(o, out)) return 1;   // (the card thread first, then the engine thread)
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
        printf("usb: warning: %s at %.3f s: counter step %+d frames (7 is normal), %u us after the previous completion\n",
               ev.step > 7 ? "GAP" : "LATE", (ev.at_us - t0) / 1e6, ev.step, ev.since_us);
      print_stall(t0);
      watch_rt("USB", mac::ob_thread_port(), &g_usb_rt, t0);
    }
    watch_rt("engine", mac::engine_thread_port(), &g_engine_rt, t0);
    int64_t t = mac::now_us();
    for (TimedMidi& m : sysex)   // (fake only: main is then the queue's one producer, as CoreMIDI's thread with a Rytm)
      if (!m.sent && t - t0 >= (int64_t)(m.at * 1e6)) m.sent = mac::midi_bytes_in(m.bytes.data(), (int)m.bytes.size());
    if (seconds > 0 && t - t0 >= (int64_t)(seconds * 1e6)) break;
    if (t < next) continue;
    while (next <= t) next += 1000000;
    double dt = (t - last_t) / 1e6;
    last_t = t;
    long long sec = (t - t0) / 1000000;
    mac::EngineStats e = mac::engine_stats_take();
    uint32_t under = mac::g_out.Underflows();
    char fifo[96];
    snprintf(fifo, sizeof fifo, "fifo min %u under %u  render max %u us pass max %u us",
             e.level_min == 0xFFFFFFFFu ? 0 : e.level_min, under, e.render_max_us, e.pass_max_us);
    // Warnings any second, verbose or not: a counter that moved since the last second
    static uint32_t was_under, was_sx_drop, was_bytes_drop, was_log_drop;
    if (under != was_under) printf("audio: warning: %u underruns at %lld s (%u in all): the FIFO ran dry\n", under - was_under, sec, under);
    if (e.sysex_dropped != was_sx_drop || e.bytes_dropped != was_bytes_drop)
      printf("midi: warning: from the Rytm, %u SysEx and %u bytes dropped in all\n", e.sysex_dropped, e.bytes_dropped);
    if (g_log_dropped != was_log_drop) printf("sidecar-mac: warning: %u log lines dropped in all\n", (unsigned)g_log_dropped);
    was_under = under, was_sx_drop = e.sysex_dropped, was_bytes_drop = e.bytes_dropped, was_log_drop = g_log_dropped;
    static bool said_rt;   // the real-time requests: a refusal is a warning; what was granted, verbose only
    if (!said_rt) {
      said_rt = true;
      char trt[96];   // copied: the stats struct is a temporary
      snprintf(trt, sizeof trt, "%s", fake ? mac::fake_stats_take().rt : mac::ob_stats_take().rt);
      if (g_verbose || strstr(e.rt, "REFUSED") || strstr(trt, "REFUSED"))
        printf("sidecar-mac: %sengine thread %s; %s thread %s\n", strstr(e.rt, "REFUSED") || strstr(trt, "REFUSED") ? "warning: " : "",
               e.rt, fake ? "fake Rytm" : "USB", trt);
    }
    if (fake) {
      mac::FakeStats f = mac::fake_stats_take();
      static uint32_t was_late;
      if (f.late != was_late) printf("fake: warning: %u blocks late at %lld s (the thread woke too late)\n", f.late - was_late, sec);
      was_late = f.late;
      float vp = 0;
      for (int c = 4; c < 12; ++c) vp = f.out_peak[c] > vp ? f.out_peak[c] : vp;
      if (g_verbose)
        printf("%4lld s  fake %5.0f blocks/s late %u (max %u us)  %s  voices peak %.1f dBFS\n", sec,
               (f.blocks - last_blocks) / dt, f.late, f.max_late_us, fifo, peak_db(vp));
      last_blocks = f.blocks;
    } else {
      mac::ObStats s = mac::ob_stats_take();
      mac::MidiStats m = mac::midi_stats();
      // State changes, said once each: the USB link's state, the Rytm's MIDI port, its hello
      static std::string was_state;
      static int was_port = -1;
      static uint32_t was_hellos, was_err, was_starved;
      if (was_state != s.state) printf("usb: %s\n", s.state), was_state = s.state;
      int port = m.have_in && m.have_out;
      if (port != was_port) printf("midi: %s%s\n", port ? "the Rytm's port: " : "no Rytm MIDI port", port ? m.in_name : ""), was_port = port;
      if (e.hellos != was_hellos) printf("rytm: hello: the Sidecar is connected\n"), was_hellos = e.hellos;
      uint32_t err = s.in_err + s.out_err;
      if (err != was_err) printf("usb: warning: %u transfer errors in all (IN %u, OUT %u)\n", err, s.in_err, s.out_err), was_err = err;
      if (s.out_starved != was_starved)
        printf("usb: warning: no free OUT transfer %u times in all\n", s.out_starved), was_starved = s.out_starved;
      if (g_verbose && s.streaming) {
        float rp = 0, sp = 0;   // the Rytm's MAIN (IN 0/1), and its voice stems (IN 2..9: the send FX's input)
        for (int c = 0; c < 2; ++c) rp = s.in_peak[c] > rp ? s.in_peak[c] : rp;
        for (int c = 2; c < 10; ++c) sp = s.in_peak[c] > sp ? s.in_peak[c] : sp;
        printf("%4lld s  usb %5.0f blocks/s gaps %u late %u err %u/%u starved %u max gap %u us cb max %u us (write %u read %u)  %s  midi in "
               "%u out %u notes/cc %u hellos %u trigs %u  rytm main %.1f stems %.1f dBFS\n",
               sec, (s.in_blocks - last_blocks) / dt, s.gaps, s.late, s.in_err, s.out_err, s.out_starved, s.max_gap_us,
               s.cb_max_us, s.write_max_us, s.read_max_us, fifo, e.sysex_in, m.sysex_out, e.channel_in, e.hellos,
               e.trigs, peak_db(rp), peak_db(sp));
      }
      last_blocks = s.in_blocks;
    }
  }

  // Going down as the Pi does. A restart for another state folder is its planned reboot (kernel.cpp StopAndReboot):
  // the Rytm told (bridge::going_down: FILL's key claim dropped, sent by the engine's next tick), then the stream
  // stopped. A quit is the Pi 5's power-off (StopAndPowerOff): the audio faded out, a take ended, the Rytm told, the
  // stream stopped, then the card's work drained (the take's files closed, the edits saved; 3 s at most) while the
  // engine and card threads still run, as cores 3 and 0 do there.
  bool restart = mac::engine_restart_wanted();
  auto stop_transport = [&] { if (fake) mac::fake_stop(); else mac::ob_stop(); };
  if (restart) {
    bridge::going_down();
    usleep(20000);
    stop_transport();
  } else {
    mac::transport_fade_out();
    usleep(30000);   // the 20 ms fade out to the Rytm: no click
    mac::rec_end_take();
    bridge::going_down();
    usleep(20000);
    stop_transport();
    bridge::save_flush(true);
    unsigned t_drain = (unsigned)mac::now_us();
    pwrbtn::Drain drain(t_drain);
    unsigned secs, now;
    do {
      usleep(1000);
      now = (unsigned)mac::now_us();
    } while (!drain.Done(mac::rec_ui_state(&secs) == 0 && bridge::save_settled(), now));
    if (drain.TimedOut(now))
      printf("sidecar-mac: warning: the card's work did not finish in %u s (recorder %s, saves %s): stopped anyway\n",
             pwrbtn::kDrainCapUs / 1000000, mac::rec_ui_state(&secs) == 0 ? "done" : "busy", bridge::save_settled() ? "done" : "pending");
    else if (g_verbose)
      printf("sidecar-mac: the card's work done in %u ms\n", (now - t_drain) / 1000);
  }
  mac::engine_stop();
  mac::rec_stop();
  log_drain();
  if (g_log_dropped) printf("sidecar-mac: %u log lines dropped (the log ring was full)\n", (unsigned)g_log_dropped);
  mac::EngineStats e = mac::engine_stats_take();
  printf("sidecar-mac: stopped after %.1f s: %llu render blocks, %u underruns, %u SysEx in (%u dropped), %u out\n",
         (mac::now_us() - t0) / 1e6, (unsigned long long)e.blocks, mac::g_out.Underflows(), e.sysex_in, e.sysex_dropped,
         e.sysex_out);
  if (restart) {   // another box's state folder: start again, as the Pi restarts (sidecar_emu does the same)
    printf("sidecar-mac: restarting for another state folder\n");
    execvp(argv[0], argv);   // (vp: argv[0] as typed, a name found on the PATH too)
    perror("sidecar-mac: restart");
    return 1;
  }
  return 0;
}
