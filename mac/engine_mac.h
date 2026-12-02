// mac/engine_mac.h - the Sidecar engine on a Mac: one engine thread doing what the Pi's control core does (the ticks,
// rendering the voices to the output FIFO's target, one idle step), fed by a transport (ob_iokit: the Rytm over USB;
// fake_rytm: a stand-in clock) and the Rytm's SysEx (midi_coremidi). docs/macos-port.md, section 3.
//
// Threads and who touches what:
//   engine thread    everything in core:: (core/engine.h: single-threaded), Output::Push
//   transport thread Output::Pull and Output::Reset (the FIFO's consumer side), its own counters
//   CoreMIDI thread  midi_bytes_in (a lock-free byte queue into the engine thread), nothing else
#pragma once
#include <mach/mach_types.h>
#include <stdint.h>

#include <string>
#include <vector>

#include "output.h"

namespace mac {

extern Output g_out;   // the voices' FIFO toward the transport (pi/engine/output.h)

struct Trig {          // --trig: a note on a voice at a time of the engine's own clock, as sidecar_emu's
  double at, len;
  int voice, note;
  bool on, off;
};

struct EngineOpts {
  std::string card;               // the folder standing in for the Pi's SD card
  uint32_t fifo_target = 96;      // frames (2 ms): the Pi's USB target (pi/engine/kernel.h FifoUsb), its fifo= default
  std::vector<Trig> trigs;
  double all_off = -1;            // --all-off AT: every voice's sequencer notes off
  std::vector<std::string> cmds;  // --cmd: the Pi console's send FX / master FX / rec / play commands, run at start (sendfx=1:halo)
  bool verbose = false;           // --verbose: the send FX stats every 5 s while an FX is on
  void (*log_sink)(const char* line, int n) = nullptr;   // the recorder's log lines (Circle's CLogger on the Pi)
};

// Out to the Rytm (the MIDI side): set before engine_start. Called on the engine thread.
struct MidiOut {
  void (*sysex)(const uint8_t* m, int n) = nullptr;
  void (*short_msg)(uint8_t st, uint8_t a, uint8_t b) = nullptr;
  void (*link)(bool* up, uint32_t* gone, uint32_t* drops) = nullptr;   // the Rytm's MIDI link (null: none, --fake)
};

bool engine_start(const EngineOpts& o, const MidiOut& out);   // hooks, engine_begin, the Rytm's profile, the card thread, the engine thread
void engine_stop();                                           // joins the thread, then lets the saves settle
bool engine_restart_wanted();                                 // the core asked for a restart (another state folder)
mach_port_t engine_thread_port();                             // for main's real-time check (MACH_PORT_NULL: not running)
bool on_engine_thread();                                      // the caller is the engine thread (its log lines' ring)

// Any one thread (CoreMIDI's): the Rytm's MIDI bytes as they came, in order (SysEx, channel messages, realtime),
// queued for the engine thread, which parses them as the Pi does. False: no room, the bytes dropped (counted).
bool midi_bytes_in(const uint8_t* m, int n);

// Read by main's status line (plain counters; racy reads are fine for a display)
struct EngineStats {
  uint64_t blocks;                        // render blocks pushed
  uint32_t sysex_in, sysex_dropped, sysex_out, hellos, trigs;
  uint32_t channel_in;                    // the Rytm's channel messages (pad notes, note-offs, CCs) into the engine
  uint32_t bytes_dropped;                 // MIDI bytes lost to a full ring
  uint32_t render_max_us, pass_max_us;    // since the last take
  uint32_t level_min;                     // the FIFO's lowest level since the last take
  char rt[96];                            // what the engine thread's real-time request got
};
EngineStats engine_stats_take();          // resets the "since the last take" fields

// The transport's view, for the remote status (the Rytm's SYSTEM page) and the status line
void engine_set_streaming(bool on);

// ---- The transport's side of the audio (the USB thread, or the fake Rytm's), as the Pi's core 0 does it in
// pi/engine/ob_usb.cpp. Both transports call these, so they cannot drift apart.
// A new stream: the FIFO fades in again, the master chain's rings are forgotten.
void transport_stream_start();
// One host -> Rytm block's frames (n = 7), in ob_usb.cpp's OUT fill order: the voices from the FIFO, their sends to the
// send FX, the send FX's return, the master chain, a take's playback, the browser's preview; then the recorder's and
// the sampler's copies of the voices.
void transport_out(int32_t (*f)[12], unsigned n);
// One Rytm -> host block's frames (n = 7, the 12 channels, int32 full scale) to every IN consumer, in ob_usb.cpp's order,
// each only while it wants audio: the recorder, the sampler, the scope, GRANULAR, LIVE IN, the sidechain, stereo=measure,
// the latency click, the send FX's stems, SRC MIX.
void transport_in(const int32_t (*f)[12], unsigned n);
// Any thread: fade every OUT channel to silence over 20 ms from the next block on, as the Pi 5's power-off does
// (CObUsb::FadeOut, FadeFrames 960), so stopping the stream after it makes no click on the Rytm.
void transport_fade_out();

}  // namespace mac
