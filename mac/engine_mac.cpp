// mac/engine_mac.cpp - see engine_mac.h. The pass follows the Pi's control core (pi/engine/cores.cpp Control: the
// tick section, then render to the FIFO's target, then one idle step) with bridge.cpp's tick() for the ticks, on one
// thread: core/engine.h's rule (SysEx, ticks and idle never while a block renders) holds by construction.
#include "engine_mac.h"

#include <pthread.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

#include <atomic>

#include "core.h"
#include "device/device.h"
#include "fx/out.h"
#include "fx/out_measure.h"
#include "fx/sidechain.h"
#include "granular/granular.h"
#include "inst.h"
#include "arp/arp.h"
#include "fx/master.h"
#include "host_link.h"
#include "keys.h"
#include "mod/rytm_param.h"
#include "usbmidi_merge.h"   // DropResync (pi/engine)
#include "livein/livein.h"
#include "lfo.h"
#include "loop/loop.h"
#include "masterfx_pi.h"
#include "midi_in.h"
#include "midim/midim.h"
#include "mod/learn.h"
#include "mod/mod.h"
#include "poly.h"
#include "rec_mac.h"
#include "rec_pi.h"
#include "rt.h"
#include "samp/autosamp.h"
#include "samp/preview.h"
#include "samp/sampler.h"
#include "seq/patwrite.h"
#include "seq/rytm_dump.h"
#include "seq/seq.h"
#include "sendfx_pi.h"
#include "slots.h"
#include "song/song.h"
#include "spsc.h"
#include "ui/extra.h"
#include "ui/remote.h"
#include "user/lists.h"
#include "user/um.h"
#include "um_host.h"

using namespace core;

namespace mac {

Output g_out;

namespace {
uint64_t g_busy_us;   // the engine passes' time since the start (status_tick)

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
  if (kind == 0xB0 && n == 120) sendfx_pi::AllSoundOff();   // the send FX's tails too (the Pi's OnChannel)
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
// F8 FA FB FC (and F2), as cores.cpp OnRealtime: rec_pi::Transport (the recorder's arming, the sampler's PLAY starts,
// then STUTTER's grid in the send FX), and MIDI on USB-A while a voice sends there (bridge.cpp midim_realtime)
void on_realtime(uint8_t st, uint16_t spp) {
  rec_pi::Transport(st, spp);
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
// The Rytm's MIDI link, as the Pi's control pass reads it before its tick (cores.cpp: g_bRytmGone, g_bRytmOff,
// g_bRytmResync, then bridge.cpp rytm_gone / rytm_link / rytm_resync)
void link_tick() {
  if (!g_midi.link) return;
  static uint32_t gone_seen;
  static DropResync resync;   // pi/engine/usbmidi_merge.h: once after lost records, sending on, at most once a second
  bool up;
  uint32_t gone, drops;
  g_midi.link(&up, &gone, &drops);
  if (gone != gone_seen) {   // bridge::rytm_gone
    gone_seen = gone;
    midim::link_lost(), arp::link_lost(), master::link_lost(), mod::rp_link_lost(), core::link_lost();
  }
  midim::link_state(up);   // bridge::rytm_link
  if (resync.tick(drops, up, (uint32_t)now_us())) ui::remote_resync(), midim::resync();   // bridge::rytm_resync
}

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
// The send FX as the Rytm's kit set them, said when they change: each FX's TYPE, PRE / POST, and the 12 tracks' send
// levels to it (the SysEx 0x20 the Rytm sends). And, every 5 s while an FX is on, the Pi console's `sendfx` line:
// frames done, underruns, ring drops, the return's peak. So a silent effect can be told apart: no TYPE, no sends, no
// input, or no return.
void sendfx_watch(uint32_t ms) {
  static sendfx_pi::View was;
  static bool have;
  static uint32_t stats_ms;
  sendfx_pi::View v;
  sendfx_pi::Read(&v);
  if (!have || memcmp(&v, &was, sizeof v) != 0) {
    for (int k = 0; k < 2; ++k) {
      char sends[12 * 4 + 1] = "", *p = sends;
      for (int t = 0; t < 12; ++t) p += snprintf(p, sends + sizeof sends - p, " %d", v.send[k][t]);
      log("sendfx: FX %d %s (%s), track sends%s", k + 1, v.type[k], v.post[k] ? "POST on 0/1" : "PRE on 2/3", sends);
    }
    was = v, have = true;
  }
  if (g_o.verbose && sendfx_pi::On() && ms - stats_ms >= 5000) stats_ms = ms, sendfx_pi::Command("sendfx");
}

// The remote UI's SYSTEM page, once a second, filled as kernel.cpp's stats tick fills it: the Overbridge stream, the
// underruns, the load (one engine thread does the Pi's three cores' work: its share of the second as the first figure,
// the other two not measured), the recorder (rec_mac.h, the card thread's), U1..U5 (um::ui_view). No network yet.
void status_tick() {
  static uint32_t said;
  static uint64_t busy_was;
  uint32_t ms = now_ms();
  if (said && ms - said < 1000) return;
  uint32_t span = said ? ms - (said & ~1u) : 0;
  said = ms | 1;
  ui::RemoteStatus st = {};
  st.ob = g_streaming ? 1 : 0;
  st.underruns = g_out.Underflows();
  uint64_t busy = g_busy_us - busy_was;
  busy_was = g_busy_us;
  st.cpu[0] = span ? (int8_t)(busy / 10 / span > 100 ? 100 : busy / 10 / span) : -1;   // (busy us / (span ms * 1000)) %
  st.cpu[1] = st.cpu[2] = -1;
  unsigned secs = 0;
  int rs = rec_ui_state(&secs);   // 0 off (idle), 1 armed, 2 recording; -1 no recorder
  st.rec = rs < 0 ? 4 : rs == 2 ? 3 : rs == 1 ? 2 : 1;
  st.rec_secs = secs;
  um::UiView uv;
  if (um::ui_view(&uv))
    for (int i = 0; i < 5; i++) strncpy(st.user[i], uv.slot[i].name, sizeof st.user[i] - 1);
  ui::remote_status(st);
  sendfx_watch(ms);
}

uint64_t g_mach[kMachines];
void render_block() {
  static int16_t l[kBlock][kVoices], r[kBlock][kVoices];
  uint8_t st[kVoices] = {}, bits = 0;
  int64_t t = now_us();
  // (no stream top-up here: the Pi's RenderBlock has none; the streams are served by idle_stream and the card thread)
  seq::pre_block();
  um::pre_block();   // Plugin API 3: the block's transport snapshot for the user machines
  render_voices(l, kBlock, 0, 0, kVoices, g_mach, r, st);
  for (int v = 0; v < kVoices; ++v) bits |= st[v] ? 1 << v : 0;
  g_out.Push(l, kBlock, r, bits);
  // The send FX and the master chain on the stems and voices the transport queued, as the Pi's render core 2 runs them
  // after its block (pi/engine/cores.cpp): their returns are ready before the OUT fill that adds them.
  sendfx_pi::Render();
  masterfx_pi::Render();
  ++g_st.blocks;
  uint32_t us = (uint32_t)(now_us() - t);
  if (us > g_st.render_max_us) g_st.render_max_us = us;
}

void* engine_thread(void*) {
  pthread_setname_np("sidecar engine");
  request_rt_engine(g_st.rt, sizeof g_st.rt);
  for (const std::string& c : g_o.cmds) {   // --cmd: on this thread, as the Pi's console runs them on its control core
    if (is_rec_command(c)) continue;         // rec= / play=: core 0's on the Pi, the card thread's here (rec_mac.h)
    if (!sendfx_pi::Command(c.c_str()) && !masterfx_pi::Command(c.c_str())) log("sidecar-mac: unknown --cmd %s", c.c_str());
  }
  g_t0 = now_us();
  while (g_run) {
    int64_t t = now_us();
    bool worked = false;
    drain_midi();
    link_tick();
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
    g_busy_us += us;   // the SYSTEM page's load (status_tick)
    // Nothing to do: wait a quarter of a render block's worth of a 256-frame FIFO. The transport takes 7 frames a
    // block; a 12-frame render block frees up every 250 us.
    if (!worked) usleep(250);
  }
  return nullptr;
}

}  // namespace

// ---- the transport's side (see engine_mac.h): what pi/engine/ob_usb.cpp does on core 0, in its order
void transport_stream_start() {
  g_out.Reset();          // the FIFO's consumer side: a new stream fades in again
  masterfx_pi::Reset();   // the master chain's rings forgotten (ob_usb.cpp at each stream)
}

void transport_out(int32_t (*f)[12], unsigned n) {
  int16_t v[8][kVoices];                     // n <= 8: the voices as rendered, mono (the send FX's voice sends)
  int16_t lr[8][2 * kVoices];
  float feed[8][kVoices], pairs[8][4];       // the PRE / POST voices' stand-ins for their stems; the pairs as sent
  Output::Taps taps;
  taps.lr = lr, taps.feed = feed, taps.pairs = pairs;
  g_out.Pull(f, n, v, &taps);
  sendfx_pi::FromVoices(v, n, feed);   // the voices' sends to the FX buses
  float fx[8][4] = {};                 // each FX's own return (the sampler's FX, CHOP)
  sendfx_pi::AddReturn(f, n, fx);      // the send FX's return onto 2/3 (PRE) or 0/1 (POST)
  masterfx_pi::Process(f, n);          // the master chain over all of it
  g_Play.mix(f, n);                    // a take's playback onto MAIN L / R (rec_play.h; idle: nothing)
  preview::mix(f, n, out::device().post[0], out::device().post[1]);   // the browser's preview on POST (core/samp/preview.h; idle: nothing)
  uint8_t st = 0;                      // the voices on PRE / POST: their take files stereo
  for (int k = 0; k < kVoices; ++k) st |= out::control.route[k] != out::kTrk ? 1u << k : 0;
  g_Rec.set_stereo_voices(st);
  if (g_Rec.wants_side()) g_Rec.out_block(v, fx, n, lr, pairs);   // the voices as rendered, the FX, the pairs
  if (samp::wants_voices()) samp::voice_block(v, (int)n, lr, fx);   // the sampler's Sidecar voice (bridge::samp_voices)
}

// The IN consumers in ob_usb.cpp's order, each fed only while it wants the audio, as there
void transport_in(const int32_t (*f)[12], unsigned n) {
  const int32_t* b = &f[0][0];
  const int k = (int)n;
  if (g_Rec.wants_in()) g_Rec.in_block(f, n);   // the recorder: the selected channels into its ring (rec_pi.h)
  if (samp::wants_in() || samp::asamp_wants_in())   // the sampler and the auto-sampler (bridge::samp_in)
    samp::in_block(b, k, 12), samp::asamp_in_block(b, k, 12);
  if (ui::tap_on()) ui::tap_in(b, k, 12);                      // the remote UI's SCOPE / meters
  if (gr::live_wanted()) gr::live_in(b, k, 12);                // GRANULAR's live sources
  if (livein::wanted()) livein::in_block(b, k, 12);            // LIVE IN's AUDIO IN
  if (sc::wants_in())   // SIDECHAIN: the stems and AUDIO IN into the key bus, as they come (ob_usb.cpp, bridge::sidechain_in)
    sc::in_block(b, k, 12, 2, out::device().audio_in);   // the stems are IN 2..9
  if (out::meas::active())   // stereo=measure: MAIN L/R read back
    for (unsigned i = 0; i < n; ++i) out::meas::in_frame(f[i][0], f[i][1]);
  if (seq::cal_wanted()) seq::cal_audio(b + 2, k, 12, (int64_t)seq::frames());   // the latency click on its way back (bridge::cal_in)
  bool fx = sendfx_pi::On(), stems = masterfx_pi::WantStems();
  if (!fx && !stems) return;
  int32_t s[8][8];   // the voice stems: Rytm -> host channels 2..9 (track order)
  for (unsigned i = 0; i < n; ++i)
    for (int v = 0; v < 8; ++v) s[i][v] = f[i][2 + v];
  if (fx) sendfx_pi::FromRytm(s, n);
  if (stems) masterfx_pi::Stems(s, n);   // SRC MIX: the stems onto 0/1
}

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
  // The send FX's state (about 5.9 MB) built now, as the Pi's kernel does at boot (sendfx_pi::Init), so the first
  // Render on the real-time engine thread does not allocate it. 64-byte aligned, kept for the program's life.
  void* fx_mem = nullptr;
  if (posix_memalign(&fx_mem, 64, sendfx_pi::Bytes()) != 0) {
    fprintf(stderr, "sidecar-mac: no memory for the send FX\n");
    return false;
  }
  sendfx_pi::Init(fx_mem);
  if (!engine_begin()) {
    fprintf(stderr, "sidecar-mac: the engine did not start on %s\n", o.card.c_str());
    return false;
  }
  for (int k = 0; k < 2000 && (idle_prepare() || idle_save()); ++k) {
  }
  um::begin(host_um_exec(), "/Plugins");   // the user machines: the card's /Plugins (um_pi.cpp; the arena is um_host.cpp's MAP_JIT)
  rec_init(o.card, o.log_sink);   // the recorder's memory and the boot scan of /Recordings, as the Pi's kernel after bridge::begin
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
  livein::set_fifo((int)o.fifo_target);   // LIVE IN's latency estimate, as the Pi's kernel sets it (bridge::livein_fifo)
  // The card thread before the engine thread: once the card queue has its worker, the engine thread's card requests
  // (a stream's refill, a save) are posted to it. Started after, the engine thread's first passes would read and write
  // files itself, on a real-time thread. Its --cmd rec= / play= lines are its own (rec_mac.h).
  std::vector<std::string> rc;
  for (const std::string& c : o.cmds)
    if (is_rec_command(c)) rc.push_back(c);
  if (!rec_start(rc)) {
    fprintf(stderr, "sidecar-mac: no card thread (the recorder)\n");
    return false;
  }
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
