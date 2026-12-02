// mac/midi_coremidi.h - the Rytm's USB MIDI through CoreMIDI (docs/macos-port.md): the mods' SysEx in (whole
// messages into the engine's queue, mac::sysex_in) and the engine's SysEx and plain MIDI out. CoreMIDI owns the
// Rytm's MIDI interface (5) and shares it, so a DAW can use the same port at the same time.
#pragma once
#include <stdint.h>

namespace mac {

bool midi_start();                       // a client, an input port and the Rytm's endpoints if present now
void midi_rescan_if_changed();           // main thread: reconnect after the MIDI setup changed (a replug)
void midi_send_sysex(const uint8_t* m, int n);
void midi_send_short(uint8_t st, uint8_t a, uint8_t b);

struct MidiStats {
  bool have_in, have_out;
  uint32_t bytes_in, sysex_out, send_err;   // the parsed counts (SysEx, channel messages) are the engine's
  char in_name[64], out_name[64];
};
MidiStats midi_stats();

// The Rytm's MIDI link, as the Pi's USB side reports it to the control core (ob_usb.cpp, kernel.cpp MIDIRemoved): up
// (its destination is there), gone (how many times it went away), drops (messages for it lost: no destination, or a
// failed MIDISend). Any thread.
void midi_link(bool* up, uint32_t* gone, uint32_t* drops);

// The Rytm's MIDI packet lists that arrived between from and to (mac::now_us() times), the newest 512 kept: for the
// USB stall table. Returns how many were written to out.
struct MidiArrival {
  int64_t at_us;
  uint32_t bytes;
};
int midi_arrivals(int64_t from_us, int64_t to_us, MidiArrival* out, int cap);

}  // namespace mac
