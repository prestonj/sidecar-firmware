// mac/ob_common.h - what the Overbridge probes share (docs/macos-port.md, section 6): the stream's constants, the
// options, the counters and the anomaly log, the Mach real-time request, CoreMIDI (--midi), the report and main's loop.
// Each probe supplies only its USB transport (ob_probe.c: libusb; ob_probe_iokit.c: IOKit directly), so their numbers
// compare like for like. Header-only: each probe is one translation unit.
#pragma once
#include <CoreMIDI/CoreMIDI.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define RATE 48000
#define VID 0x1935
#define PID 0x0b48 /* Analog Rytm MKII in OVERBRIDGE mode */
#define IN_EP 0x83
#define OUT_EP 0x03
#define IFACE_IN 1
#define IFACE_OUT 2
#define ALT 3
#define FRAMES 7
#define CH 12
#define HDR 32
#define BLOCK (HDR + FRAMES * CH * 4) /* 368 */
#define MAX_XFERS 64
#define MAX_BLOCKS 8
#define EXPECT_BPS ((double)RATE / FRAMES) /* 6857.14 blocks a second */

// 32 x 2 blocks: 9.3 ms queued, what the libusb probe needed for most of the stalls it met (docs/macos-port.md)
static struct {
  double seconds;
  int xfers, blocks, tone, midi, rt;
} cfg = {60, 32, 2, 0, 0, 1};

static volatile sig_atomic_t g_stop;
static void on_sig(int s) { (void)s; g_stop = 1; }

static int64_t now_us(void) {
  static mach_timebase_info_data_t tb;
  if (!tb.denom) mach_timebase_info(&tb);
  return (int64_t)(mach_absolute_time() * tb.numer / tb.denom / 1000);
}

// ---- counters (written on the completion thread, read once a second by main)
// The counter is 16 bits (+7 a block), so it is unwrapped with a signed step: a block can only be read as early or
// late within half the counter's range. A forward jump is a gap; a step back or to the same counter is a late block or
// a duplicate, which a real engine would play in the wrong order. missing = the blocks the counter's span says the
// Rytm sent, less the distinct ones that arrived.
static struct {
  atomic_ullong in_blocks, out_blocks, gaps, gap_blocks, late, dups, bad_hdr, in_err, out_err, out_starved, in_short;
  atomic_llong missing;
} st;
static struct {
  atomic_ullong sysex, hello, trig, params, other;
} mst;

// The gap between IN completions, 10 us bins up to 20 ms: how late the Mac answers the stream.
#define HBIN_US 10
#define HBINS 2000
static uint32_t g_hist[HBINS + 1];
static int64_t g_last_in_us, g_max_gap_us, g_t0_us;
static char g_rt_msg[160] = "not tried";   // what the completion thread's time-constraint request got

// ---- the anomaly log: recorded on the completion thread, printed by main (printing there would stall the stream)
#define CTX 6
#define MAX_EVENTS 40
enum { EvGap, EvLate, EvDup };
static struct Event {
  int kind;
  int64_t at_us, since_us;
  int step;                // frames from the previous block (7 is normal)
  uint16_t ctx[CTX + 1];   // the previous CTX counters, then this one
} g_ev[MAX_EVENTS];
static atomic_int g_nev;
static uint16_t g_hist_ctr[CTX];   // the last CTX counters, oldest first
static int64_t g_since_us;         // this completion's distance from the previous one

static void record(int kind, int step, uint16_t ctr) {
  int n = atomic_load(&g_nev);
  if (n >= MAX_EVENTS) return;
  struct Event *e = &g_ev[n];
  e->kind = kind, e->step = step, e->at_us = now_us() - g_t0_us, e->since_us = g_since_us;
  memcpy(e->ctx, g_hist_ctr, sizeof g_hist_ctr);
  e->ctx[CTX] = ctr;
  atomic_store(&g_nev, n + 1);   // published after it is written
}

static uint16_t g_last_ctr;
static int g_have_ctr;
static int64_t g_pos, g_first, g_max;   // unwrapped frame counters: the last block, the first, the furthest
#define SEEN 4096                         // the last 4096 blocks' positions, for telling a duplicate from a late block
static int64_t g_seen[SEEN];

static int64_t *seen_slot(int64_t pos) { return &g_seen[(uint64_t)(pos / FRAMES) & (SEEN - 1)]; }

static void count_block(uint16_t ctr) {
  static int64_t distinct_n;
  if (!g_have_ctr) {
    g_pos = g_first = g_max = 0, g_have_ctr = 1;
    for (int i = 0; i < SEEN; i++) g_seen[i] = INT64_MIN;
  } else {
    int step = (int16_t)(uint16_t)(ctr - g_last_ctr);
    g_pos += step;
    if (step > FRAMES) {
      atomic_fetch_add(&st.gaps, 1);
      if (g_pos > g_max) atomic_fetch_add(&st.gap_blocks, (unsigned long long)((g_pos - g_max) / FRAMES - 1));
      record(EvGap, step, ctr);
    } else if (step != FRAMES) {
      int dup = *seen_slot(g_pos) == g_pos;
      atomic_fetch_add(dup ? &st.dups : &st.late, 1);
      record(dup ? EvDup : EvLate, step, ctr);
    }
  }
  int64_t *s = seen_slot(g_pos);
  distinct_n += *s != g_pos;
  *s = g_pos;
  if (g_pos < g_first) g_first = g_pos;
  if (g_pos > g_max) g_max = g_pos;
  atomic_store(&st.missing, (g_max - g_first) / FRAMES + 1 - distinct_n);
  memmove(g_hist_ctr, g_hist_ctr + 1, sizeof g_hist_ctr - sizeof g_hist_ctr[0]);
  g_hist_ctr[CTX - 1] = ctr;
  g_last_ctr = ctr;
}

// An IN transfer completed with `len` bytes: time it, count its blocks. Returns the blocks it held.
static int in_data(const uint8_t *buf, int len) {
  int64_t now = now_us();
  g_since_us = g_last_in_us ? now - g_last_in_us : 0;
  if (g_last_in_us) {
    if (g_since_us > g_max_gap_us) g_max_gap_us = g_since_us;
    int64_t b = g_since_us / HBIN_US;
    g_hist[b > HBINS ? HBINS : b]++;
  }
  g_last_in_us = now;
  if (len % BLOCK) atomic_fetch_add(&st.in_short, 1);
  int n = len / BLOCK;
  for (int k = 0; k < n; k++) {
    const uint8_t *b = buf + k * BLOCK;
    if (b[0] != 0x07 || b[1] != 0x00) atomic_fetch_add(&st.bad_hdr, 1);
    count_block((uint16_t)(b[2] << 8 | b[3]));
  }
  atomic_fetch_add(&st.in_blocks, (unsigned)n);
  return n;
}

// ---- OUT blocks: header 07 FF, the counter (+7 a block), silence, or 440 Hz at -24 dBFS on MAIN L/R (--tone)
static uint16_t g_out_ctr;
static double g_ph;

static void put_be32(uint8_t *b, int32_t v) {
  uint32_t u = (uint32_t)v;
  b[0] = u >> 24, b[1] = u >> 16, b[2] = u >> 8, b[3] = u;
}

static void fill_out_block(uint8_t *b) {
  memset(b, 0, BLOCK);
  b[0] = 0x07, b[1] = 0xFF, b[2] = g_out_ctr >> 8, b[3] = g_out_ctr & 0xFF;
  g_out_ctr += FRAMES;
  if (!cfg.tone) return;
  for (int f = 0; f < FRAMES; f++) {
    int32_t s = (int32_t)(0.063 * sin(g_ph) * 2147483647.0);
    g_ph += 2 * M_PI * 440.0 / RATE;
    if (g_ph > 2 * M_PI) g_ph -= 2 * M_PI;
    uint8_t *fr = b + HDR + 4 * CH * f;
    put_be32(fr, s), put_be32(fr + 4, s);
  }
}

// ---- the Mach real-time policy (what CoreAudio's IO threads use)
static kern_return_t set_time_constraint(double period_us, double comp_us, double constraint_us) {
  mach_timebase_info_data_t tb;
  mach_timebase_info(&tb);
  double per_us = 1000.0 * tb.denom / tb.numer;   // Mach ticks per microsecond
  thread_time_constraint_policy_data_t p = {
      .period = (uint32_t)(period_us * per_us),
      .computation = (uint32_t)(comp_us * per_us),
      .constraint = (uint32_t)(constraint_us * per_us),
      .preemptible = 1,
  };
  return thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&p,
                           THREAD_TIME_CONSTRAINT_POLICY_COUNT);
}

// The kernel refuses a computation below its minimum real-time quantum (30 us was refused on the first run). Try the
// tightest request first and step back to CoreAudio-like values; keep the first one accepted. Call on the thread.
static void request_rt(void) {
  if (!cfg.rt) {
    snprintf(g_rt_msg, sizeof g_rt_msg, "off (--no-rt)");
    return;
  }
  static const double tries[][3] = {   // period, computation, constraint (us)
      {145.8, 100, 145.8},             // one block
      {500, 250, 500},
      {1333, 500, 1333},               // 64 frames, a common CoreAudio IO size
      {2667, 1000, 2667},
  };
  kern_return_t kr = KERN_FAILURE;
  for (unsigned i = 0; i < sizeof tries / sizeof tries[0]; i++) {
    kr = set_time_constraint(tries[i][0], tries[i][1], tries[i][2]);
    if (kr == KERN_SUCCESS) {
      snprintf(g_rt_msg, sizeof g_rt_msg, "ok (period %.0f us, computation %.0f us, constraint %.0f us)", tries[i][0],
               tries[i][1], tries[i][2]);
      return;
    }
  }
  snprintf(g_rt_msg, sizeof g_rt_msg, "REFUSED for every setting tried (last: %s, %d)", mach_error_string(kr), kr);
}

// ---- CoreMIDI (--midi): the mods' SysEx from a patched Rytm (interface 5 is CoreMIDI's; neither probe claims it)
static uint8_t g_sx[4096];
static int g_sxn = -1;

static void sysex_done(void) {
  if (g_sxn < 6 || g_sx[1] != 0x7D || g_sx[2] != 0x52 || g_sx[3] != 0x54) return;
  atomic_fetch_add(&mst.sysex, 1);
  switch (g_sx[4]) {
    case 0x35: atomic_fetch_add(&mst.hello, 1); break;    // RUI_HELLO (sim/protocol.py)
    case 0x04: atomic_fetch_add(&mst.trig, 1); break;     // TRIG_PARAMS
    case 0x03: atomic_fetch_add(&mst.params, 1); break;   // PARAMS
    default: atomic_fetch_add(&mst.other, 1);
  }
}

static void midi_read(const MIDIPacketList *pl, void *ref, void *src) {
  (void)ref, (void)src;
  const MIDIPacket *p = &pl->packet[0];
  for (UInt32 i = 0; i < pl->numPackets; i++, p = MIDIPacketNext(p))
    for (UInt16 k = 0; k < p->length; k++) {
      uint8_t c = p->data[k];
      if (c >= 0xF8) continue;   // realtime may sit inside a SysEx
      if (c == 0xF0) g_sxn = 0;
      else if (c & 0x80 && c != 0xF7) {
        g_sxn = -1;   // another status: no SysEx in progress
        continue;
      }
      if (g_sxn < 0) continue;
      if (g_sxn < (int)sizeof g_sx) g_sx[g_sxn++] = c;
      if (c == 0xF7) sysex_done(), g_sxn = -1;
    }
}

static int midi_setup(void) {
  MIDIClientRef client;
  MIDIPortRef port;
  if (MIDIClientCreate(CFSTR("ob_probe"), NULL, NULL, &client) != noErr) return printf("[midi] no CoreMIDI client\n"), -1;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  if (MIDIInputPortCreate(client, CFSTR("in"), midi_read, NULL, &port) != noErr) return printf("[midi] no input port\n"), -1;
#pragma clang diagnostic pop
  int found = 0;
  for (ItemCount i = 0; i < MIDIGetNumberOfSources(); i++) {
    MIDIEndpointRef src = MIDIGetSource(i);
    CFStringRef name = NULL;
    char buf[128] = "";
    if (MIDIObjectGetStringProperty(src, kMIDIPropertyDisplayName, &name) == noErr && name) {
      CFStringGetCString(name, buf, sizeof buf, kCFStringEncodingUTF8);
      CFRelease(name);
    }
    if (strstr(buf, "Rytm")) {
      MIDIPortConnectSource(port, src, NULL);
      printf("[midi] listening to \"%s\"\n", buf);
      found++;
    }
  }
  if (!found) printf("[midi] no CoreMIDI source with \"Rytm\" in its name\n");
  return found ? 0 : -1;
}

// ---- report
static void print_events(int *shown) {
  static const char *kind[] = {"GAP", "LATE", "DUP"};
  int n = atomic_load(&g_nev);
  for (; *shown < n; ++*shown) {
    const struct Event *e = &g_ev[*shown];
    printf("  ! %-4s at %.3f s, step %+d frames, %lld us after the previous completion, counters:", kind[e->kind],
           e->at_us / 1e6, e->step, (long long)e->since_us);
    for (int i = 0; i <= CTX; i++) printf(i == CTX ? " [%u]" : " %u", e->ctx[i]);
    printf("\n");
    if (*shown == MAX_EVENTS - 1) printf("  (no more events are logged; the counts go on)\n");
  }
}

static int64_t hist_pct_us(uint64_t n, double p) {
  uint64_t target = (uint64_t)(n * p), c = 0;
  for (int i = 0; i <= HBINS; i++)
    if ((c += g_hist[i]) >= target) return (int64_t)i * HBIN_US;
  return (int64_t)HBINS * HBIN_US;
}

static int report(double secs) {
  unsigned long long in = st.in_blocks;
  long long missing = st.missing;
  double bps = secs > 0 ? in / secs : 0;
  printf("\n== Overbridge, %.1f s ==\n", secs);
  printf("IN  %llu blocks, %.1f a second (expected %.1f), bad headers %llu, errors %llu, odd lengths %llu\n", in, bps,
         EXPECT_BPS, (unsigned long long)st.bad_hdr, (unsigned long long)st.in_err, (unsigned long long)st.in_short);
  printf("    order: %llu forward gaps (%llu blocks skipped), %llu late blocks, %llu duplicates, %lld blocks never "
         "arrived\n",
         (unsigned long long)st.gaps, (unsigned long long)st.gap_blocks, (unsigned long long)st.late,
         (unsigned long long)st.dups, missing);
  printf("OUT %llu blocks, errors %llu, no free OUT transfer %llu times\n", (unsigned long long)st.out_blocks,
         (unsigned long long)st.out_err, (unsigned long long)st.out_starved);
  uint64_t n = 0;
  for (int i = 0; i <= HBINS; i++) n += g_hist[i];
  if (n)
    printf("time between IN completions (us, %d us bins): expected %.0f | p50 %lld p99 %lld p99.9 %lld p99.99 %lld max "
           "%lld\n",
           HBIN_US, 1e6 * FRAMES * cfg.blocks / RATE, (long long)hist_pct_us(n, .5), (long long)hist_pct_us(n, .99),
           (long long)hist_pct_us(n, .999), (long long)hist_pct_us(n, .9999), (long long)g_max_gap_us);
  printf("completion thread real-time policy: %s\n", g_rt_msg);
  if (cfg.midi)
    printf("MIDI: mods SysEx %llu (hello 0x35: %llu, trig 0x04: %llu, params 0x03: %llu, other: %llu)\n",
           (unsigned long long)mst.sysex, (unsigned long long)mst.hello, (unsigned long long)mst.trig,
           (unsigned long long)mst.params, (unsigned long long)mst.other);

  // PASS: the full rate, every block once and in order, no errors, OUT kept up. MARGINAL: the full rate and fewer than
  // 1 block in 10000 missing, out of order or not answered. Else FAIL.
  unsigned long long bad = (unsigned long long)(missing > 0 ? missing : 0) + st.late + st.dups + st.out_starved;
  int rate_ok = fabs(bps - EXPECT_BPS) < 0.01 * EXPECT_BPS;
  int clean = !bad && !st.in_err && !st.out_err && !st.bad_hdr && !st.in_short;
  double share = in ? (double)bad / (double)in : 1;
  const char *v = rate_ok && clean ? "PASS" : rate_ok && !st.out_err && share < 1e-4 ? "MARGINAL" : "FAIL";
  printf("\nverdict: %s", v);
  if (!clean) printf(" (%llu of %llu blocks affected, 1 in %.0f)", bad, in, bad ? in / (double)bad : 0.0);
  printf("\n");
  return v[0] == 'P' ? 0 : 1;
}

// ---- main: options, MIDI, the transport's setup, its completion thread, a line a second, the report
struct Transport {
  const char *name;
  int (*setup)(void);         // open the Rytm, set alt 3, queue the IN transfers; non-zero: could not start
  void *(*thread)(void *);    // the completion thread: calls request_rt(), runs until g_stop, then cancels
  void (*teardown)(void);     // after the thread has joined
};

static int probe_main(int argc, char **argv, const struct Transport *tr) {
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--seconds") && i + 1 < argc) cfg.seconds = atof(argv[++i]);
    else if (!strcmp(argv[i], "--xfers") && i + 1 < argc) cfg.xfers = atoi(argv[++i]);
    else if (!strcmp(argv[i], "--blocks") && i + 1 < argc) cfg.blocks = atoi(argv[++i]);
    else if (!strcmp(argv[i], "--tone")) cfg.tone = 1;
    else if (!strcmp(argv[i], "--midi")) cfg.midi = 1;
    else if (!strcmp(argv[i], "--no-rt")) cfg.rt = 0;
    else {
      fprintf(stderr,
              "usage: %s [--seconds N (60)] [--xfers N (32, max %d)] [--blocks N per transfer (2, max %d)] [--tone] "
              "[--midi] [--no-rt]\n",
              argv[0], MAX_XFERS, MAX_BLOCKS);
      return 2;
    }
  }
  if (cfg.xfers < 1 || cfg.xfers > MAX_XFERS || cfg.blocks < 1 || cfg.blocks > MAX_BLOCKS || cfg.seconds <= 0) {
    fprintf(stderr, "%s: --xfers 1..%d, --blocks 1..%d, --seconds > 0\n", tr->name, MAX_XFERS, MAX_BLOCKS);
    return 2;
  }
  signal(SIGINT, on_sig), signal(SIGTERM, on_sig);
  printf("[probe] transport: %s\n", tr->name);
  if (cfg.midi) midi_setup();   // a missing Rytm MIDI port is reported, not fatal
  if (tr->setup()) return 2;

  pthread_t th;
  int64_t t0 = g_t0_us = now_us(), last = t0, next = t0 + 1000000;   // lines on whole seconds from the start
  pthread_create(&th, NULL, tr->thread, NULL);
  unsigned long long last_in = 0;
  int shown = 0;
  while (!g_stop) {
    usleep(20000);
    int64_t t = now_us();
    print_events(&shown);
    if (t >= next) {
      unsigned long long in = st.in_blocks;
      printf("%5lld s  IN %6.0f/s  missing %lld  late %llu  dup %llu  IN err %llu  OUT %llu err %llu starved %llu  "
             "max IN gap %lld us",
             (long long)((next - t0) / 1000000), (in - last_in) * 1e6 / (t - last), (long long)st.missing,
             (unsigned long long)st.late, (unsigned long long)st.dups, (unsigned long long)st.in_err,
             (unsigned long long)st.out_blocks, (unsigned long long)st.out_err, (unsigned long long)st.out_starved,
             (long long)g_max_gap_us);
      if (cfg.midi) printf("  sysex %llu", (unsigned long long)mst.sysex);
      printf("\n");
      fflush(stdout);
      last = t, last_in = in;
      while (next <= t) next += 1000000;
    }
    if (t - t0 >= (int64_t)(cfg.seconds * 1e6)) g_stop = 1;
  }
  double secs = (now_us() - t0) / 1e6;
  pthread_join(th, NULL);
  print_events(&shown);
  tr->teardown();
  return report(secs);
}
