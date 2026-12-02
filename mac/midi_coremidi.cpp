// mac/midi_coremidi.cpp - see midi_coremidi.h. The Rytm's endpoints are found by name ("Rytm" in the display name),
// as Phase 0's probe did. Every byte the Rytm sends goes to the engine thread, which parses it with the Pi's own
// parser (pi/engine/midi_in.cpp).
#include "midi_coremidi.h"

#include <CoreMIDI/CoreMIDI.h>
#include <string.h>

#include <atomic>

#include "engine_mac.h"
#include "rt.h"

#pragma clang diagnostic ignored "-Wdeprecated-declarations"   // MIDIInputPortCreate / MIDISend: still the plain way in C

namespace mac {
namespace {

MIDIClientRef g_client;
MIDIPortRef g_in_port, g_out_port;
MIDIEndpointRef g_src;                     // main thread only (connect)
std::atomic<MIDIEndpointRef> g_dst{0};     // main writes it at a (re)connect, the engine thread reads it to send
std::atomic<bool> g_changed{false};
std::atomic<bool> g_up{false};
std::atomic<uint32_t> g_gone{0}, g_drops{0};
// One writer each: the names and have_* main's (connect), bytes_in CoreMIDI's thread, sysex_out / send_err the
// engine thread's; midi_stats copies them on main.
MidiStats g_st;
std::atomic<uint32_t> g_bytes_in{0}, g_sysex_out{0}, g_send_err{0};

// When each packet list arrived and how many bytes it held, for the USB stall table (do the Rytm's MIDI bursts line
// up with the Overbridge stalls?). Written here only; read racily by main, which is fine for a diagnostic.
constexpr int kArr = 512;
MidiArrival g_arr[kArr];
std::atomic<uint32_t> g_arr_n{0};

void read_proc(const MIDIPacketList* pl, void*, void*) {
  {
    uint32_t bytes = 0;
    const MIDIPacket* q = &pl->packet[0];
    for (UInt32 i = 0; i < pl->numPackets; ++i, q = MIDIPacketNext(q)) bytes += q->length;
    uint32_t n = g_arr_n.load(std::memory_order_relaxed);
    g_arr[n % kArr] = MidiArrival{now_us(), bytes};
    g_arr_n.store(n + 1, std::memory_order_release);
  }
  // Every byte, in order, to the engine thread: it parses the stream as the Pi does (SysEx, the pads' notes and their
  // note-offs, CCs, realtime). Parsing here and passing only SysEx on lost the note-offs (a held note on PLAITS).
  const MIDIPacket* p = &pl->packet[0];
  for (UInt32 i = 0; i < pl->numPackets; ++i, p = MIDIPacketNext(p)) {
    g_bytes_in.fetch_add(p->length, std::memory_order_relaxed);
    midi_bytes_in(p->data, p->length);
  }
}

void notify_proc(const MIDINotification* n, void*) {
  if (n->messageID == kMIDIMsgSetupChanged) g_changed = true;
}

bool named_rytm(MIDIObjectRef o, char* name, int cap) {
  CFStringRef s = nullptr;
  name[0] = 0;
  if (MIDIObjectGetStringProperty(o, kMIDIPropertyDisplayName, &s) != noErr || !s) return false;
  CFStringGetCString(s, name, cap, kCFStringEncodingUTF8);
  CFRelease(s);
  return strstr(name, "Rytm") != nullptr;
}

void connect() {
  if (g_src) MIDIPortDisconnectSource(g_in_port, g_src);
  g_src = 0;
  MIDIEndpointRef dst = 0;
  g_st.have_in = g_st.have_out = false;
  for (ItemCount i = 0; i < MIDIGetNumberOfSources(); ++i) {
    MIDIEndpointRef e = MIDIGetSource(i);
    if (!named_rytm(e, g_st.in_name, sizeof g_st.in_name)) continue;
    if (MIDIPortConnectSource(g_in_port, e, nullptr) == noErr) g_src = e, g_st.have_in = true;
    break;
  }
  for (ItemCount i = 0; i < MIDIGetNumberOfDestinations(); ++i) {
    MIDIEndpointRef e = MIDIGetDestination(i);
    if (named_rytm(e, g_st.out_name, sizeof g_st.out_name)) {
      dst = e, g_st.have_out = true;
      break;
    }
  }
  g_dst = dst;
  bool up = dst != 0;
  if (g_up.exchange(up) && !up) ++g_gone;   // the Rytm's MIDI went away (kernel.cpp MIDIRemoved: g_bRytmGone)
}

void send_bytes(const uint8_t* m, int n) {
  if (n <= 0 || n > 65535) return;
  MIDIEndpointRef dst = g_dst;
  if (!dst) {   // nowhere to send it: lost, as a Pi's record while umidi1 is gone
    ++g_drops;
    return;
  }
  // a packet list big enough for one packet of n bytes
  static Byte buf[65536 + 1024];
  MIDIPacketList* pl = (MIDIPacketList*)buf;
  MIDIPacket* p = MIDIPacketListInit(pl);
  p = MIDIPacketListAdd(pl, sizeof buf, p, 0, (ByteCount)n, m);
  if (!p || MIDISend(g_out_port, dst, pl) != noErr) ++g_send_err, ++g_drops;
}

}  // namespace

bool midi_start() {
  if (MIDIClientCreate(CFSTR("Sidecar"), notify_proc, nullptr, &g_client) != noErr) return false;
  if (MIDIInputPortCreate(g_client, CFSTR("from Rytm"), read_proc, nullptr, &g_in_port) != noErr) return false;
  if (MIDIOutputPortCreate(g_client, CFSTR("to Rytm"), &g_out_port) != noErr) return false;
  connect();
  return true;
}

void midi_rescan_if_changed() {
  if (g_changed.exchange(false)) connect();
}

// The engine thread is the only sender: send_bytes' static buffer needs no lock.
void midi_send_sysex(const uint8_t* m, int n) {
  ++g_sysex_out;
  send_bytes(m, n);
}
// A message's length from its status byte: program change, channel pressure, MTC quarter frame and song select take one
// data byte, song position two, tune request and the realtime bytes none.
static int short_len(uint8_t st) {
  if (st < 0xF0) return (st & 0xF0) == 0xC0 || (st & 0xF0) == 0xD0 ? 2 : 3;
  if (st == 0xF1 || st == 0xF3) return 2;
  if (st == 0xF2) return 3;
  return 1;
}
void midi_send_short(uint8_t st, uint8_t a, uint8_t b) {
  uint8_t m[3] = {st, a, b};
  send_bytes(m, short_len(st));
}

MidiStats midi_stats() {
  MidiStats s = g_st;
  s.bytes_in = g_bytes_in, s.sysex_out = g_sysex_out, s.send_err = g_send_err;
  return s;
}

void midi_link(bool* up, uint32_t* gone, uint32_t* drops) { *up = g_up, *gone = g_gone, *drops = g_drops; }

int midi_arrivals(int64_t from_us, int64_t to_us, MidiArrival* out, int cap) {
  uint32_t n = g_arr_n.load(std::memory_order_acquire);
  int k = 0;
  for (uint32_t i = n > (uint32_t)kArr ? n - kArr : 0; i < n && k < cap; ++i) {
    MidiArrival a = g_arr[i % kArr];
    if (a.at_us >= from_us && a.at_us <= to_us) out[k++] = a;
  }
  return k;
}

}  // namespace mac
