// mac/ob_iokit.h - the Rytm MKII's Overbridge stream on IOKit (docs/macos-port.md: what Phase 0's ob_probe_iokit.c
// measured clean for 10 minutes): interfaces 1 (IN 0x83) and 2 (OUT 0x03) at alt 3, the async event sources on a
// run loop owned by a real-time thread, one OUT block per IN block, the OUT frames from the engine's FIFO (mac::g_out).
// The thread waits for the Rytm, streams, and goes back to waiting when it is unplugged.
#pragma once
#include <mach/mach_types.h>
#include <stdint.h>

namespace mac {

struct ObStats {
  uint64_t in_blocks, out_blocks;
  uint32_t gaps, late, in_err, out_err, out_starved, opens;
  uint32_t max_gap_us;      // the longest time between IN completions since the last take
  uint32_t cb_max_us;       // the longest an IN completion took to handle (counting, the OUT block) since the last take
  uint32_t write_max_us;    // the longest WritePipeAsync call (queuing an OUT block) since the last take
  uint32_t read_max_us;     // the longest ReadPipeAsync call (queuing an IN read again) since the last take
  float in_peak[12];        // the Rytm's 12 channels to the host, the largest |sample| since the last take (0..1)
  bool streaming;
  const char* state;        // waiting / streaming / why it stopped (a string literal: swapped whole, never torn)
  char rt[96];              // written once, before the first take
};

// A step of the Rytm's block counter other than +7 (a gap forward, a late block back), for main to print. The first
// 64 waiting are kept; more are counted in ObStats only.
struct ObEvent {
  int64_t at_us;         // mac::now_us() when it arrived
  int step;              // frames from the previous block
  uint32_t since_us;     // time since the previous IN completion
};
bool ob_take_event(ObEvent* e);

// The flight recorder around a stall (a completion more than 1 ms after the one before): the completions before and
// after it, for main to print. One at a time; stalls while one waits are counted (seen) but not captured.
struct ObRec {
  int64_t at_us;      // when the completion was handled
  uint32_t since_us;  // time since the previous one
  uint16_t ctr;       // the block's frame counter
  int16_t step;       // its step from the previous block (7 is normal)
  uint16_t cb_us;     // how long its handling took
  uint8_t queued;     // reads still queued in IOKit as it was handled
};
struct ObStall {
  ObRec e[64];
  int n, trigger;     // entries; the index of the stall's first completion
};
bool ob_take_stall(ObStall* s, uint32_t* seen);
mach_port_t ob_thread_port();   // the USB thread, for main's real-time check (MACH_PORT_NULL when not running)

bool ob_start(int in_reads);   // the thread; false if it could not be created
void ob_stop();                // aborts the pipes, closes the interfaces, joins
// A copy of the counters (each read whole, so a figure can be a completion old). The "since the last take" maxima and
// peaks are reset by the USB thread itself at its next completion: it stays their only writer.
ObStats ob_stats_take();

}  // namespace mac
