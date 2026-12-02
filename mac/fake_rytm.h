// mac/fake_rytm.h - a stand-in for the Rytm's Overbridge clock, for testing the Mac engine with no Rytm (docs/
// macos-port.md, section 5): a real-time thread takes 7 frames from the engine's FIFO every 145.8 us of wall clock, as
// the USB completions do, and measures what came out. It sends no hello and no SysEx: play it with --trig.
//
// What it covers: the threads, the FIFO, the engine pass and the render keeping up in real time on this Mac.
// What it does not: USB (ob_iokit), the Rytm's OS and protocol (for those: tools/sidecar_emu.cpp with analog-emu).
#pragma once
#include <stdint.h>

#include <string>

namespace mac {

// wav: the 12 OUT channels, 32-bit, written at the end. burst_at >= 0: a 50 ms 1 kHz tone at -12 dBFS on IN channel
// burst_ch (2..9 are the Rytm's voice stems, as a drum hit on that track) at that time, for the send FX's input.
bool fake_start(const std::string& wav, double seconds, double burst_at = -1, int burst_ch = 2);
void fake_stop();

struct FakeStats {
  uint64_t blocks;
  uint32_t late;             // blocks whose deadline had passed by more than one block when the thread woke
  uint32_t max_late_us;
  float out_peak[12];        // since the last take
  char rt[96];
};
FakeStats fake_stats_take();

}  // namespace mac
