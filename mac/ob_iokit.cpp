// mac/ob_iokit.cpp - see ob_iokit.h. Wire format: teensy/libraries/RytmHost/ob_block.h (used here). The Pi's driver for the same
// stream: pi/engine/ob_usb.cpp. Every completion and resubmission runs on this file's thread.
#include "ob_iokit.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/usb/IOUSBLib.h>
#include <math.h>
#include <string.h>
#include <unistd.h>

#include <atomic>

#include "engine_mac.h"
#include "ob_block.h"   // the wire format, shared with the Pi's driver (teensy/libraries/RytmHost)
#include "rt.h"
#include "spsc.h"

namespace mac {
namespace {

// The Rytm MKII's Overbridge stream, as ob_block.h describes it
constexpr int kVid = ob::kVid, kPid = ob::kPidRytmMk2;
constexpr int kIfIn = ob::kInIface, kIfOut = ob::kOutIface, kAlt = ob::kAlt;
constexpr uint8_t kEpIn = ob::kInEp, kEpOut = ob::kOutEp;
constexpr int kFrames = ob::kFramesPerBlock, kCh = ob::kChannels, kBlock = ob::block_bytes(kCh);   // 368 bytes
constexpr int kMaxReads = 32, kOutPool = 32;

typedef IOUSBInterfaceInterface942** Intf;

pthread_t g_thread;
std::atomic<bool> g_run{false};
int g_reads = 8;
ObStats g_st;   // written on the USB thread only; ob_stats_take copies it and asks for the take fields' reset
std::atomic<const char*> g_state{""};        // g_st.state's value, swapped whole
std::atomic<bool> g_reset_req{false};        // main asked: the maxima and peaks start over (in_done does it)

Intf g_if_in, g_if_out;
UInt8 g_pipe_in, g_pipe_out;
CFRunLoopSourceRef g_src_in, g_src_out;
uint8_t g_inbuf[kMaxReads][kBlock], g_outbuf[kOutPool][kBlock];
bool g_out_busy[kOutPool];
int g_in_live, g_out_live;
bool g_lost;          // the device went away (or a pipe failed for good): back to waiting
uint16_t g_last_ctr, g_out_ctr;
bool g_have_ctr;
int64_t g_last_in_us;
uint32_t g_since_us;              // this completion's distance from the previous one
Spsc<ObEvent, 64> g_events;       // this thread pushes, main pops (ob_take_event)

// The flight recorder: the last kRec IN completions. A completion more than kStallUs after the one before starts a
// capture: kRecBefore entries before it, kRecAfter after, published whole for main to print (ob_take_stall). What it
// tells: after a stall, completions arriving in a burst (small gaps, the queued reads emptying) mean the reads were
// done but our thread was not running; completions at their normal pace mean the reads were not completing at all
// (the USB stack or the controller stopped polling, or the Rytm stopped sending).
constexpr int kRec = 128, kRecBefore = 24, kRecAfter = 40, kStallUs = 1000;
ObRec g_rec[kRec];
uint32_t g_rec_n;                 // completions recorded so far
int g_capture_left = -1;          // completions still to record for a capture in progress (-1: none)
uint32_t g_capture_at;            // the stall's index in g_rec_n terms
ObStall g_stall;                  // the published capture
std::atomic<bool> g_stall_ready{false};
uint32_t g_stalls_seen;

void set_state(const char* s) { g_state.store(s, std::memory_order_release); }
bool state_has(const char* w) { return strstr(g_state.load(std::memory_order_acquire), w) != nullptr; }

// ---- completions
void out_done(void* refcon, IOReturn r, void* arg0) {
  int i = (int)(intptr_t)refcon;
  g_out_live--, g_out_busy[i] = false;
  if (r == kIOReturnSuccess) g_st.out_blocks += (uintptr_t)arg0 / kBlock;
  else if (r != kIOReturnAborted) ++g_st.out_err;
}

// One host -> Rytm block: header 07 FF, the counter (+7 a block), then 7 frames of the 12 channels from the FIFO
// (silence when it is empty: Output counts that as an underflow).
void send_out() {
  int i = 0;
  while (i < kOutPool && g_out_busy[i]) i++;
  if (i == kOutPool) {
    ++g_st.out_starved;
    return;
  }
  int32_t fr[kFrames][kCh];
  transport_out(fr, kFrames);   // the voices, the send FX return, the master chain (engine_mac.h)
  uint8_t* b = g_outbuf[i];
  ob::write_header(b, g_out_ctr);
  g_out_ctr += kFrames;
  for (int f = 0; f < kFrames; ++f)
    for (int c = 0; c < kCh; ++c) ob::put_be32(b + ob::kHeaderBytes + 4 * (kCh * f + c), fr[f][c]);
  g_out_busy[i] = true;
  int64_t t = now_us();
  IOReturn r = (*g_if_out)->WritePipeAsync(g_if_out, g_pipe_out, b, kBlock, out_done, (void*)(intptr_t)i);
  uint32_t us = (uint32_t)(now_us() - t);
  if (us > g_st.write_max_us) g_st.write_max_us = us;
  if (r != kIOReturnSuccess) g_out_busy[i] = false, ++g_st.out_err;
  else g_out_live++;
}

void in_done(void* refcon, IOReturn r, void* arg0);

bool submit_in(int i) {
  int64_t t = now_us();
  IOReturn r = (*g_if_in)->ReadPipeAsync(g_if_in, g_pipe_in, g_inbuf[i], kBlock, in_done, (void*)(intptr_t)i);
  uint32_t us = (uint32_t)(now_us() - t);
  if (us > g_st.read_max_us) g_st.read_max_us = us;
  if (r != kIOReturnSuccess) return false;
  g_in_live++;
  return true;
}

void record(int64_t now, uint16_t ctr, int step, uint32_t cb_us) {
  ObRec& e = g_rec[g_rec_n % kRec];
  e.at_us = now, e.since_us = g_since_us, e.ctr = ctr, e.step = (int16_t)step, e.cb_us = (uint16_t)(cb_us > 65535 ? 65535 : cb_us);
  e.queued = (uint8_t)g_in_live;   // reads still queued as this one is handled (before it is queued again)
  ++g_rec_n;
  if (g_capture_left < 0 && g_since_us > (uint32_t)kStallUs && g_rec_n > kRecBefore) {
    ++g_stalls_seen;
    if (!g_stall_ready) g_capture_left = kRecAfter, g_capture_at = g_rec_n - 1;   // one capture at a time
  }
  if (g_capture_left > 0 && --g_capture_left == 0) {
    int n = 0;
    for (uint32_t k = g_capture_at - kRecBefore; k < g_rec_n && n < kRecBefore + kRecAfter; ++k) g_stall.e[n++] = g_rec[k % kRec];
    g_stall.n = n, g_stall.trigger = kRecBefore;
    g_stall_ready = true;   // main takes it; until then a new stall is only counted
    g_capture_left = -1;
  }
}

void in_done(void* refcon, IOReturn r, void* arg0) {
  int64_t t_cb = now_us();
  int i = (int)(intptr_t)refcon;
  g_in_live--;
  if (g_reset_req.exchange(false, std::memory_order_acq_rel)) {   // ob_stats_take's reset, done by the only writer
    g_st.max_gap_us = g_st.cb_max_us = g_st.write_max_us = g_st.read_max_us = 0;
    memset(g_st.in_peak, 0, sizeof g_st.in_peak);
  }
  if (r == kIOReturnAborted || !g_run || g_lost) return;
  if (r == kIOReturnNoDevice || r == kIOReturnNotResponding || r == kIOReturnNotAttached) {
    g_lost = true;
    set_state("the Rytm went away");
    return;
  }
  if (r == kIOReturnSuccess && (uintptr_t)arg0 == (uintptr_t)kBlock) {
    int64_t now = now_us();
    g_since_us = g_last_in_us ? (uint32_t)(now - g_last_in_us) : 0;
    if (g_since_us > g_st.max_gap_us) g_st.max_gap_us = g_since_us;
    g_last_in_us = now;
    const uint8_t* b = g_inbuf[i];
    uint16_t ctr = ob::block_counter(b);
    int step = kFrames;
    if (g_have_ctr) {   // a step other than +7: a gap (forward) or a late block (back); the audio plays on regardless
      step = (int16_t)(uint16_t)(ctr - g_last_ctr);
      if (step > kFrames) ++g_st.gaps;
      else if (step < kFrames) ++g_st.late;
      if (step != kFrames) g_events.push(ObEvent{now, step, g_since_us});
    }
    g_last_ctr = ctr, g_have_ctr = true;
    int32_t in[kFrames][kCh];   // the Rytm's 12 channels, int32 full scale
    for (int f = 0; f < kFrames; ++f)
      for (int c = 0; c < kCh; ++c) {
        in[f][c] = ob::block_sample(b, kCh, f, c);
        float a = fabsf((float)in[f][c] / 2147483648.0f);
        if (a > g_st.in_peak[c]) g_st.in_peak[c] = a;
      }
    ++g_st.in_blocks;
    transport_in(in, kFrames);   // the voice stems to the send FX and the master chain
    send_out();                  // the Rytm is the clock: one OUT block per IN block
    uint32_t cb = (uint32_t)(now_us() - t_cb);
    if (cb > g_st.cb_max_us) g_st.cb_max_us = cb;
    record(now, ctr, step, cb);
  } else {
    ++g_st.in_err;
    if (r == kIOUSBPipeStalled) (*g_if_in)->ClearPipeStallBothEnds(g_if_in, g_pipe_in);
  }
  if (!submit_in(i)) {
    ++g_st.in_err;
    if (g_in_live == 0) {   // no read left queued: nothing would complete again, so the stream is over (reopened)
      g_lost = true;
      set_state("the Overbridge reads could not be queued again");
    }
  }
}

// ---- open / close
io_service_t find_interface(int number) {
  CFMutableDictionaryRef m = IOServiceMatching(kIOUSBHostInterfaceClassName);
  if (!m) return IO_OBJECT_NULL;
  // vendor + product + interface number match only together with the configuration value (the probes found)
  SInt32 v[4] = {kVid, kPid, 1, number};
  const char* k[4] = {kUSBHostMatchingPropertyVendorID, kUSBHostMatchingPropertyProductID,
                      kUSBHostMatchingPropertyConfigurationValue, kUSBHostMatchingPropertyInterfaceNumber};
  for (int i = 0; i < 4; ++i) {
    CFNumberRef n = CFNumberCreate(nullptr, kCFNumberSInt32Type, &v[i]);
    CFStringRef s = CFStringCreateWithCString(nullptr, k[i], kCFStringEncodingASCII);
    CFDictionarySetValue(m, s, n);
    CFRelease(n), CFRelease(s);
  }
  return IOServiceGetMatchingService(kIOMainPortDefault, m);   // consumes m
}

void close_intf(Intf& intf) {
  if (!intf) return;
  (*intf)->USBInterfaceClose(intf);
  (*intf)->Release(intf);
  intf = nullptr;
}

// Interface `number` at alt 3 and the pipe ref of endpoint `ep`; nullptr with the reason in the state line.
Intf open_interface(int number, uint8_t ep, UInt8* pipe) {
  io_service_t svc = find_interface(number);
  if (svc == IO_OBJECT_NULL) return nullptr;   // no Rytm in OVERBRIDGE mode (yet): the caller keeps waiting
  IOCFPlugInInterface** plug = nullptr;
  SInt32 score = 0;
  kern_return_t kr = IOCreatePlugInInterfaceForService(svc, kIOUSBInterfaceUserClientTypeID, kIOCFPlugInInterfaceID, &plug, &score);
  IOObjectRelease(svc);
  if (kr != KERN_SUCCESS || !plug) return set_state("no USB user client for the Rytm's interface"), nullptr;
  Intf intf = nullptr;
  (*plug)->QueryInterface(plug, CFUUIDGetUUIDBytes(kIOUSBInterfaceInterfaceID942), (LPVOID*)&intf);
  IODestroyPlugInInterface(plug);
  if (!intf) return set_state("IOUSBInterfaceInterface942 not available"), nullptr;
  IOReturn r = (*intf)->USBInterfaceOpen(intf);
  if (r != kIOReturnSuccess) {
    set_state(r == kIOReturnExclusiveAccess ? "warning: the Overbridge interfaces are busy: another program has them (Elektron's Overbridge Engine, or another sidecar-mac)"
                                            : "could not open the Rytm's Overbridge interface");
    (*intf)->Release(intf);
    return nullptr;
  }
  if ((*intf)->SetAlternateInterface(intf, kAlt) != kIOReturnSuccess) {
    set_state("the Rytm refused the Overbridge alt setting");
    close_intf(intf);
    return nullptr;
  }
  UInt8 neps = 0;
  (*intf)->GetNumEndpoints(intf, &neps);
  *pipe = 0;
  for (UInt8 p = 1; p <= neps; p++) {
    UInt8 dir, num, type, interval;
    UInt16 mps;
    if ((*intf)->GetPipeProperties(intf, p, &dir, &num, &type, &mps, &interval) != kIOReturnSuccess) continue;
    if ((uint8_t)(num | (dir == kUSBIn ? 0x80 : 0)) == ep && mps == kBlock) *pipe = p;
  }
  if (!*pipe) {
    set_state("the Rytm's Overbridge endpoint is not 368 bytes: another box or another mode");
    close_intf(intf);
    return nullptr;
  }
  (*intf)->ClearPipeStallBothEnds(intf, *pipe);
  return intf;
}

// One stream: open, queue the reads, run until stopped or lost, then drain and close. True if it streamed at all.
bool stream_once(CFRunLoopRef rl) {
  if (!(g_if_in = open_interface(kIfIn, kEpIn, &g_pipe_in))) return false;
  if (!(g_if_out = open_interface(kIfOut, kEpOut, &g_pipe_out))) return close_intf(g_if_in), false;
  if ((*g_if_in)->CreateInterfaceAsyncEventSource(g_if_in, &g_src_in) != kIOReturnSuccess ||
      (*g_if_out)->CreateInterfaceAsyncEventSource(g_if_out, &g_src_out) != kIOReturnSuccess) {
    set_state("no async event source for the Rytm's pipes");
    close_intf(g_if_in), close_intf(g_if_out);
    return false;
  }
  CFRunLoopAddSource(rl, g_src_in, kCFRunLoopDefaultMode);
  CFRunLoopAddSource(rl, g_src_out, kCFRunLoopDefaultMode);
  g_lost = g_have_ctr = false;
  g_last_in_us = 0, g_in_live = g_out_live = 0;
  memset(g_out_busy, 0, sizeof g_out_busy);
  transport_stream_start();   // the FIFO fades in again, the master chain starts fresh (pi/engine/ob_usb.cpp does the same)
  bool ok = true;
  for (int i = 0; i < g_reads && ok; ++i) ok = submit_in(i);
  if (ok) {
    ++g_st.opens;
    g_st.streaming = true;
    engine_set_streaming(true);
    set_state("streaming");
    while (g_run && !g_lost) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, false);
  } else {
    set_state("could not queue the Overbridge reads");
  }
  g_st.streaming = false;
  engine_set_streaming(false);
  (*g_if_in)->AbortPipe(g_if_in, g_pipe_in);
  (*g_if_out)->AbortPipe(g_if_out, g_pipe_out);
  for (int k = 0; k < 50 && (g_in_live > 0 || g_out_live > 0); ++k) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
  CFRunLoopRemoveSource(rl, g_src_in, kCFRunLoopDefaultMode);
  CFRunLoopRemoveSource(rl, g_src_out, kCFRunLoopDefaultMode);
  CFRelease(g_src_in), CFRelease(g_src_out);
  g_src_in = g_src_out = nullptr;
  close_intf(g_if_in), close_intf(g_if_out);
  return true;
}

void* ob_thread(void*) {
  pthread_setname_np("sidecar usb");
  request_rt_block(g_st.rt, sizeof g_st.rt);
  CFRunLoopRef rl = CFRunLoopGetCurrent();
  while (g_run) {
    if (!g_st.streaming && !state_has("busy") && !state_has("went away"))   // those stay until it changes
      set_state("waiting for an Analog Rytm MKII in OVERBRIDGE mode");
    if (!stream_once(rl))
      for (int k = 0; k < 10 && g_run; ++k) usleep(100000);   // look again in a second
  }
  return nullptr;
}

}  // namespace

bool ob_start(int in_reads) {
  g_reads = in_reads < 1 ? 1 : in_reads > kMaxReads ? kMaxReads : in_reads;
  g_st = {};
  g_reset_req = false;
  set_state("starting");
  g_run = true;
  return pthread_create(&g_thread, nullptr, ob_thread, nullptr) == 0;
}

void ob_stop() {
  if (!g_run) return;
  g_run = false;
  pthread_join(g_thread, nullptr);
}

bool ob_take_event(ObEvent* e) { return g_events.pop(e); }

bool ob_take_stall(ObStall* s, uint32_t* seen) {
  *seen = g_stalls_seen;
  if (!g_stall_ready) return false;
  *s = g_stall;
  g_stall_ready = false;
  return true;
}

mach_port_t ob_thread_port() { return g_run ? pthread_mach_thread_np(g_thread) : MACH_PORT_NULL; }

ObStats ob_stats_take() {
  ObStats s = g_st;
  s.state = g_state.load(std::memory_order_acquire);
  g_reset_req.store(true, std::memory_order_release);
  return s;
}

}  // namespace mac
