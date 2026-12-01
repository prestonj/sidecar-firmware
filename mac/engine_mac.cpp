// mac/engine_mac.cpp - see engine_mac.h. The pass follows the Pi's control core (pi/engine/cores.cpp Control: the
// tick section, then render to the FIFO's target, then one idle step) with bridge.cpp's tick() for the ticks, on one
// thread: core/engine.h's rule (SysEx, ticks and idle never while a block renders) holds by construction.
#include "engine_mac.h"

#include <pthread.h>
#include <string.h>
#include <unistd.h>

#include <atomic>

#include "core.h"
#include "device/device.h"
#include "fx/out.h"
#include "inst.h"
#include "keys.h"
#include "lfo.h"
#include "loop/loop.h"
#include "midi_in.h"
#include "midim/midim.h"
#include "mod/learn.h"
#include "mod/mod.h"
#include "poly.h"
#include "rt.h"
#include "samp/autosamp.h"
#include "samp/sampler.h"
#include "seq/patwrite.h"
#include "seq/rytm_dump.h"
#include "seq/seq.h"
#include "slots.h"
#include "song/song.h"
#include "spsc.h"
#include "ui/remote.h"
#include "user/lists.h"
#include "user/um.h"

using namespace core;

namespace mac {

Output g_out;

namespace {

EngineOpts g_o;
MidiOut g_midi;
pthread_t g_thread;
std::atomic<bool> g_run{false}, g_restart{false}, g_streaming{false};
EngineStats g_st;   // the engine thread writes; engine_stats_take reads and resets the take fields
std::atomic<uint32_t> g_bytes_dropped{0};   // MIDI bytes the full ring refused (counted, as the Pi's "lost")

// The Rytm's MIDI, CoreMIDI thread -> engine thread: the whole byte stream in order, in a lock-free ring (one
// producer, one consumer). The engine thread takes it as the Pi's control core does (pi/engine/cores.cpp: g_MidiIn's
// loop, FromRytm, OnChannel, OnRealtime): every byte to the readers of long answers first (bridge.cpp rytm_byte), then
// through the Pi's own parser (pi/engine/midi_in.cpp) into whole SysEx messages, channel messages and realtime bytes.
Spsc<uint8_t, 1u << 16> g_rx;

void on_sysex(const uint8_t* m, int n) {
  if (n >= 5 && m[1] == 0x7D && m[2] == 0x52 && m[3] == 0x54) {
    if (m[4] == 0x35) ++g_st.hellos;   // RUI_HELLO (sim/protocol.py): the Rytm's USB came up
    else if (m[4] == 0x04) ++g_st.trigs;
  }
  engine_sysex(m, n);
}
// The Rytm's channel messages: its pads' notes and their note-offs, its CCs. As the Pi's OnChannel with the mods on
// (no note adapter): the LFOs' TRIG and MIDI learn (bridge.cpp lfo_midi), then the pads' notes and live chords
// (poly::midi, which also releases a channel's held notes on CC 120 / 123: the Rytm's double stop). The Pi also tells
// its send FX about CC 120 (sendfx_pi::AllSoundOff); the send FX come to the Mac in Phase 2.
// The stuck-note check (a held PLAITS note after hammering the CHRO pads): the Rytm's notes as it sent them, kept here
// apart from the core, so a stuck note can be told apart: the Rytm never sent its note-off (a note listed below as held
// for seconds), or it did and the core kept the note anyway (core/poly.h: a note-off within kStealMs = 5 ms of
// another note-on counts as the Rytm's mono steal and is kept; each one is logged).
struct RawNote {
  bool on, told;
  uint32_t ms;
};
RawNote g_raw[16][128];

void on_channel(uint8_t st, uint8_t d1, uint8_t d2) {
  ++g_st.channel_in;
  int kind = st & 0xF0, ch = st & 0x0F, n = d1 & 0x7F;
  if (kind == 0x90 && d2) g_raw[ch][n] = {true, false, now_ms()};
  else if (kind == 0x80 || kind == 0x90) g_raw[ch][n].on = false;
  else if (kind == 0xB0 && (n == 120 || n == 123)) {
    log("midi: CC %d (%s) on channel %d from the Rytm", n, n == 120 ? "all sound off" : "all notes off", ch + 1);
    for (auto& r : g_raw[ch]) r.on = false;
  }
  lfo::midi_in(st, d1, d2);
  learn::midi(0, st, d1, d2);   // port 0: the Rytm's own CCs
  uint32_t steals = poly::stats().mono_steals;
  poly::midi(st, d1, d2);
  if (poly::stats().mono_steals != steals)
    log("midi: channel %d note %d: its note-off kept as the Rytm's mono steal (core/poly.h kStealMs)", ch + 1, n);
}

void raw_check() {   // once a second: a note the Rytm has not released for 3 s, said once
  static uint32_t said;
  uint32_t ms = now_ms();
  if (ms - said < 1000) return;
  said = ms;
  for (int ch = 0; ch < 16; ++ch)
    for (int n = 0; n < 128; ++n) {
      RawNote& r = g_raw[ch][n];
      if (r.on && !r.told && ms - r.ms > 3000)
        r.told = true, log("midi: the Rytm has held channel %d note %d for %u ms: no note-off from it yet", ch + 1, n, ms - r.ms);
    }
}
// F8 FA FB FC (and F2): to MIDI on USB-A while a voice sends there (bridge.cpp midim_realtime). The Pi's recorder
// takes them too (rec_pi::Transport); the recorder comes to the Mac in Phase 2.
void on_realtime(uint8_t st, uint16_t) {
  if (st != 0xF2) midim::realtime(st);
}
MidiIn g_midi_in(on_sysex, on_channel, on_realtime);

void drain_midi() {
  uint8_t b;
  while (g_rx.pop(&b)) {
    rytm_dump::byte(b);   // the Rytm pattern dump's reader: its answer outgrows the parser's 512 bytes
    patwrite::byte(b);    // the pattern writer's answers (FILL)
    song::byte(b);        // SONG RECORD: the whole stream
    g_midi_in.Feed(b);
  }
}

void to_rytm(const uint8_t* m, int n) {
  ++g_st.sysex_out;
  if (g_midi.sysex) g_midi.sysex(m, n);
}
void box_midi(uint8_t st, uint8_t a, uint8_t b) {   // the keys' forward queue (core/keys.h): plain MIDI to the Rytm
  if (g_midi.short_msg) g_midi.short_msg(st, a, b);
}
void on_restart() { g_restart = true; }

// --trig / --all-off: the sequencer's way into a voice (core/inst.h), on the engine's clock since the start
int64_t g_t0;
void trigs_due() {
  double t = (now_us() - g_t0) / 1e6;
  if (g_o.all_off >= 0 && t >= g_o.all_off) {
    g_o.all_off = -1;
    for (int v = 0; v < kVoices; ++v) inst::seq_off(v, -1);
    for (auto& x : g_o.trigs) x.off = true;
  }
  for (auto& x : g_o.trigs) {
    seq::PolyCfg cfg = {};
    if (!x.on && t >= x.at) x.on = true, inst::seq_on(x.voice, x.note, 100, cfg);
    if (!x.off && t >= x.at + x.len) x.off = true, inst::seq_off(x.voice, x.note);
  }
}

// bridge.cpp tick(): the core's ticks only (the Pi's display views and its stats queue are not here)
void tick() {
  if (!hooks.slot_ask) slots_1d(5000);   // the user machines (core/user/um.cpp) send their own 1D
  ui::remote_tick(now_ms());              // nothing while the Rytm's remote page is closed; asks for a hello again
  mod::tick(now_us());
  loop::tick(now_us());
  device::tick(now_us());
  poly::tick(now_ms());
  seq::tick(now_ms());
  song::tick(now_ms());
  samp::tick();
  samp::asamp_tick();
}

// The remote UI's status (the Rytm's SYSTEM page), once a second, as the Pi's stats tick queues it
void status_tick() {
  static uint32_t said;
  uint32_t ms = now_ms();
  if (said && ms - said < 1000) return;
  said = ms | 1;
  ui::RemoteStatus st = {};
  st.ob = g_streaming ? 1 : 0;
  st.underruns = g_out.Underflows();
  ui::remote_status(st);
}

uint64_t g_mach[kMachines];
void render_block() {
  static int16_t l[kBlock][kVoices], r[kBlock][kVoices];
  uint8_t st[kVoices] = {}, bits = 0;
  int64_t t = now_us();
  refill_neediest(4 * kBlock);
  seq::pre_block();
  um::pre_block();   // Plugin API 3: the block's transport snapshot for the user machines
  render_voices(l, kBlock, 0, 0, kVoices, g_mach, r, st);
  for (int v = 0; v < kVoices; ++v) bits |= st[v] ? 1 << v : 0;
  g_out.Push(l, kBlock, r, bits);
  ++g_st.blocks;
  uint32_t us = (uint32_t)(now_us() - t);
  if (us > g_st.render_max_us) g_st.render_max_us = us;
}

void* engine_thread(void*) {
  pthread_setname_np("sidecar engine");
  request_rt_engine(g_st.rt, sizeof g_st.rt);
  g_t0 = now_us();
  while (g_run) {
    int64_t t = now_us();
    bool worked = false;
    drain_midi();
    tick();
    status_tick();
    raw_check();
    trigs_due();
    uint32_t level = g_out.Level();
    if (level < g_st.level_min) g_st.level_min = level;
    while (g_out.Level() + kBlock <= g_o.fifo_target) render_block(), worked = true;
    if (idle_prepare() || idle_save()) worked = true;
    else {
      idle_stream();
      if (um::idle()) worked = true;   // the user machines: one bounded step
      lists::idle();                   // the pool / lists JSON, when it changed
    }
    uint32_t us = (uint32_t)(now_us() - t);
    if (us > g_st.pass_max_us) g_st.pass_max_us = us;
    // Nothing to do: wait a quarter of a render block's worth of a 256-frame FIFO. The transport takes 7 frames a
    // block; a 12-frame render block frees up every 250 us.
    if (!worked) usleep(250);
  }
  return nullptr;
}

}  // namespace

bool midi_bytes_in(const uint8_t* m, int n) {
  if (n <= 0) return true;
  if ((uint32_t)n > (1u << 16) - g_rx.size()) {   // one producer: the room cannot shrink while we push
    g_bytes_dropped += (uint32_t)n;
    return false;
  }
  for (int i = 0; i < n; ++i) g_rx.push(m[i]);
  return true;
}

void engine_set_streaming(bool on) { g_streaming = on; }
bool engine_restart_wanted() { return g_restart; }
mach_port_t engine_thread_port() { return g_run ? pthread_mach_thread_np(g_thread) : MACH_PORT_NULL; }

EngineStats engine_stats_take() {
  EngineStats s = g_st;
  s.sysex_in = g_midi_in.SysExCount(), s.sysex_dropped = g_midi_in.SysExDropped(), s.bytes_dropped = g_bytes_dropped;
  g_st.render_max_us = g_st.pass_max_us = 0;
  g_st.level_min = 0xFFFFFFFFu;
  return s;
}

bool engine_start(const EngineOpts& o, const MidiOut& out) {
  g_o = o, g_midi = out;
  g_st = {};
  g_st.level_min = 0xFFFFFFFFu;
  snprintf(g_st.rt, sizeof g_st.rt, "not started");
  host_set_card(o.card.c_str());
  hooks.to_rytm = to_rytm;
  hooks.device_restart = on_restart;
  keys::set_forward(box_midi);
  if (!engine_begin()) {
    fprintf(stderr, "sidecar-mac: the engine did not start on %s\n", o.card.c_str());
    return false;
  }
  for (int k = 0; k < 2000 && (idle_prepare() || idle_save()); ++k) {
  }
  // The Rytm MKII's profile, as the Pi's driver sets it at a USB claim (core/device/device.cpp by_usb)
  const device::Profile* box = device::by_usb(0x1935, 0x0b48);
  if (!box) {
    fprintf(stderr, "sidecar-mac: no device profile for the Analog Rytm MKII\n");
    return false;
  }
  out::set_device(box->audio);
  if (out::device().channels != Output::kChannels) {
    fprintf(stderr, "sidecar-mac: the Rytm's profile has %d OUT channels, the output stage %d\n", out::device().channels,
            Output::kChannels);
    return false;
  }
  g_out.SetOutControl(&out::control);   // the voices' OUT routes (core/fx/out.h), as the Pi's kernel sets it
  g_out.SetMode(Output::kTracks);       // the Pi's default (out=tracks): each voice on its track's channel
  g_out.SetFifoTarget(o.fifo_target);
  g_run = true;
  pthread_attr_t a;
  pthread_attr_init(&a);
  pthread_attr_setstacksize(&a, 8u << 20);   // the core's render path keeps sizeable buffers on the stack
  int r = pthread_create(&g_thread, &a, engine_thread, nullptr);
  pthread_attr_destroy(&a);
  return r == 0;
}

void engine_stop() {
  if (!g_run) return;
  g_run = false;
  pthread_join(g_thread, nullptr);
  // the edits that wait to settle, written now (as the Pi's power-off does), then the saves until nothing is left
  idle_flush(true);
  for (int k = 0; k < 5000 && !idle_settled(); ++k) {
    if (!idle_prepare() && !idle_save()) idle_stream();
    usleep(1000);
  }
}

}  // namespace mac
