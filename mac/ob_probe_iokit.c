// mac/ob_probe_iokit.c - phase 0b of docs/macos-port.md, without libusb: the same probe on IOKit's USB user client.
//
// Why: ob_probe.c (libusb) met stalls of up to 18.7 ms in a 10-minute run with its event thread real-time. libusb's
// macOS backend takes IOKit's completions on an internal run-loop thread of its own, at normal priority, and only then
// hands them to the caller's thread, so that thread is the likely one stalling [inferred]. Here the interfaces' async
// event sources sit on our own run loop, on a thread with the Mach time-constraint policy: IOKit calls our completions
// on it directly, with nothing between. If the stalls stay, they come from below user space; if they go, the port's
// transport should be IOKit.
//
// The same stream as ob_probe.c: interfaces 1 (IN) and 2 (OUT) at alt 3, interrupt IN 0x83 / OUT 0x03, 368-byte
// blocks, one OUT block per IN block. The counting, the report and the options are ob_common.h's.
//
//   ob_probe_iokit [--seconds N] [--xfers N] [--blocks N] [--tone] [--midi] [--no-rt]
//
// Quit Elektron's Overbridge Engine first: it holds the same interfaces.
// Exit status: 0 PASS, 1 FAIL or MARGINAL, 2 could not start.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/usb/IOUSBLib.h>

#include "ob_common.h"

typedef IOUSBInterfaceInterface942 **Intf;

static Intf g_if_in, g_if_out;
static UInt8 g_pipe_in, g_pipe_out;   // pipe refs (1-based, the interface's endpoint order at alt 3)
static CFRunLoopSourceRef g_src_in, g_src_out;
static uint8_t g_inbuf[MAX_XFERS][MAX_BLOCKS * BLOCK], g_outbuf[MAX_XFERS][MAX_BLOCKS * BLOCK];
static int g_out_busy[MAX_XFERS];   // completion thread only
static int g_in_live, g_out_live;   // reads and writes still owned by IOKit (for the clean stop)

static const char *ioret(IOReturn r) {
  switch (r) {
    case kIOReturnSuccess: return "success";
    case kIOReturnExclusiveAccess: return "exclusive access (another app has the interface)";
    case kIOReturnAborted: return "aborted";
    case kIOReturnNoDevice: return "no device";
    case kIOReturnNotResponding: return "not responding";
    case kIOReturnUnderrun: return "underrun";
    case kIOReturnOverrun: return "overrun";
    case kIOUSBPipeStalled: return "pipe stalled";
    case kIOUSBTransactionTimeout: return "transaction timeout";
    default: return mach_error_string(r);
  }
}

// ---- completions (all on the completion thread's run loop)
static void out_done(void *refcon, IOReturn r, void *arg0) {
  int i = (int)(intptr_t)refcon;
  g_out_live--;
  g_out_busy[i] = 0;
  if (r == kIOReturnSuccess) atomic_fetch_add(&st.out_blocks, (unsigned)((uintptr_t)arg0 / BLOCK));
  else if (r != kIOReturnAborted) atomic_fetch_add(&st.out_err, 1);
}

static void send_out(int nblocks) {   // the Rytm is the clock: as many OUT blocks as IN blocks arrived
  int i = 0;
  while (i < cfg.xfers && g_out_busy[i]) i++;
  if (i == cfg.xfers) {
    atomic_fetch_add(&st.out_starved, 1);
    return;
  }
  for (int k = 0; k < nblocks; k++) fill_out_block(g_outbuf[i] + k * BLOCK);
  g_out_busy[i] = 1;
  IOReturn r = (*g_if_out)->WritePipeAsync(g_if_out, g_pipe_out, g_outbuf[i], (UInt32)(nblocks * BLOCK), out_done,
                                           (void *)(intptr_t)i);
  if (r != kIOReturnSuccess) g_out_busy[i] = 0, atomic_fetch_add(&st.out_err, 1);
  else g_out_live++;
}

static void in_done(void *refcon, IOReturn r, void *arg0);

static int submit_in(int i) {
  IOReturn r = (*g_if_in)->ReadPipeAsync(g_if_in, g_pipe_in, g_inbuf[i], (UInt32)(cfg.blocks * BLOCK), in_done,
                                         (void *)(intptr_t)i);
  if (r != kIOReturnSuccess) return (int)r;
  g_in_live++;
  return 0;
}

static void in_done(void *refcon, IOReturn r, void *arg0) {
  int i = (int)(intptr_t)refcon;
  g_in_live--;
  if (r == kIOReturnAborted || g_stop) return;
  if (r == kIOReturnSuccess) {
    int n = in_data(g_inbuf[i], (int)(uintptr_t)arg0);
    if (n) send_out(n);
  } else {
    atomic_fetch_add(&st.in_err, 1);
    if (r == kIOUSBPipeStalled) (*g_if_in)->ClearPipeStallBothEnds(g_if_in, g_pipe_in);
  }
  if (submit_in(i)) atomic_fetch_add(&st.in_err, 1);
}

// ---- setup
static io_service_t find_interface(int number) {
  CFMutableDictionaryRef m = IOServiceMatching(kIOUSBHostInterfaceClassName);
  if (!m) return IO_OBJECT_NULL;
  // The USB family matches an interface on fixed key sets: vendor + product + interface number counts only together
  // with the configuration value (without it, nothing matches).
  SInt32 vid = VID, pid = PID, cfgv = 1, ifn = number;
  CFNumberRef nv = CFNumberCreate(NULL, kCFNumberSInt32Type, &vid), np = CFNumberCreate(NULL, kCFNumberSInt32Type, &pid),
              nc = CFNumberCreate(NULL, kCFNumberSInt32Type, &cfgv), ni = CFNumberCreate(NULL, kCFNumberSInt32Type, &ifn);
  CFDictionarySetValue(m, CFSTR(kUSBHostMatchingPropertyVendorID), nv);
  CFDictionarySetValue(m, CFSTR(kUSBHostMatchingPropertyProductID), np);
  CFDictionarySetValue(m, CFSTR(kUSBHostMatchingPropertyConfigurationValue), nc);
  CFDictionarySetValue(m, CFSTR(kUSBHostMatchingPropertyInterfaceNumber), ni);
  CFRelease(nv), CFRelease(np), CFRelease(nc), CFRelease(ni);
  return IOServiceGetMatchingService(kIOMainPortDefault, m);   // consumes m
}

// Open interface `number`, select alt 3, and find the pipe ref of endpoint `ep`. Returns NULL with a reason printed.
static Intf open_interface(int number, uint8_t ep, UInt8 *pipe) {
  io_service_t svc = find_interface(number);
  if (svc == IO_OBJECT_NULL) {
    printf("[iokit] no interface %d of an Analog Rytm MKII in OVERBRIDGE mode (%04x:%04x).\n"
           "        Check: the USB cable, SETTINGS > SYSTEM > USB CONFIG on the Rytm is OVERBRIDGE.\n",
           number, VID, PID);
    return NULL;
  }
  IOCFPlugInInterface **plug = NULL;
  SInt32 score = 0;
  kern_return_t kr =
      IOCreatePlugInInterfaceForService(svc, kIOUSBInterfaceUserClientTypeID, kIOCFPlugInInterfaceID, &plug, &score);
  IOObjectRelease(svc);
  if (kr != KERN_SUCCESS || !plug) {
    printf("[iokit] interface %d: no user client plug-in (%s)\n", number, mach_error_string(kr));
    return NULL;
  }
  Intf intf = NULL;
  HRESULT hr = (*plug)->QueryInterface(plug, CFUUIDGetUUIDBytes(kIOUSBInterfaceInterfaceID942), (LPVOID *)&intf);
  IODestroyPlugInInterface(plug);
  if (hr || !intf) {
    printf("[iokit] interface %d: IOUSBInterfaceInterface942 not available\n", number);
    return NULL;
  }
  IOReturn r = (*intf)->USBInterfaceOpen(intf);
  if (r != kIOReturnSuccess) {
    printf("[iokit] opening interface %d failed: %s.\n"
           "        Most likely Elektron's Overbridge Engine (or another app) has it: quit it and run again.\n",
           number, ioret(r));
    (*intf)->Release(intf);
    return NULL;
  }
  if ((r = (*intf)->SetAlternateInterface(intf, ALT)) != kIOReturnSuccess) {
    printf("[iokit] interface %d: alt setting %d failed: %s\n", number, ALT, ioret(r));
    (*intf)->USBInterfaceClose(intf), (*intf)->Release(intf);
    return NULL;
  }
  UInt8 neps = 0;
  (*intf)->GetNumEndpoints(intf, &neps);
  *pipe = 0;
  for (UInt8 p = 1; p <= neps; p++) {
    UInt8 dir, num, type, interval;
    UInt16 mps;
    if ((*intf)->GetPipeProperties(intf, p, &dir, &num, &type, &mps, &interval) != kIOReturnSuccess) continue;
    uint8_t addr = (uint8_t)(num | (dir == kUSBIn ? 0x80 : 0));
    printf("[iokit] interface %d alt %d pipe %u: ep %02x %s %u B, interval %u\n", number, ALT, p, addr,
           type == kUSBInterrupt ? "interrupt" : type == kUSBBulk ? "bulk" : "other", mps, interval);
    if (addr == ep) *pipe = p;
  }
  if (!*pipe) {
    printf("[iokit] interface %d: endpoint %02x not found at alt %d\n", number, ep, ALT);
    (*intf)->USBInterfaceClose(intf), (*intf)->Release(intf);
    return NULL;
  }
  (*intf)->ClearPipeStallBothEnds(intf, *pipe);
  return intf;
}

static int iokit_setup(void) {
  if (!(g_if_in = open_interface(IFACE_IN, IN_EP, &g_pipe_in))) return -1;
  if (!(g_if_out = open_interface(IFACE_OUT, OUT_EP, &g_pipe_out))) return -1;
  IOReturn r;
  if ((r = (*g_if_in)->CreateInterfaceAsyncEventSource(g_if_in, &g_src_in)) != kIOReturnSuccess ||
      (r = (*g_if_out)->CreateInterfaceAsyncEventSource(g_if_out, &g_src_out)) != kIOReturnSuccess) {
    printf("[iokit] no async event source: %s\n", ioret(r));
    return -1;
  }
  printf("[iokit] streaming: %d IN reads of %d block(s) (%d B) in flight, OUT %s\n", cfg.xfers, cfg.blocks,
         cfg.blocks * BLOCK, cfg.tone ? "a 440 Hz tone at -24 dBFS on MAIN L/R" : "silence");
  return 0;
}

// The completion thread: real-time, both async sources on its own run loop, the reads queued from here so that every
// completion and resubmission happens on this thread.
static void *iokit_thread(void *arg) {
  (void)arg;
  request_rt();
  printf("[rt] completion thread real-time policy: %s\n", g_rt_msg);
  CFRunLoopRef rl = CFRunLoopGetCurrent();
  CFRunLoopAddSource(rl, g_src_in, kCFRunLoopDefaultMode);
  CFRunLoopAddSource(rl, g_src_out, kCFRunLoopDefaultMode);
  for (int i = 0; i < cfg.xfers; i++) {
    int r = submit_in(i);
    if (r) {
      printf("[iokit] IN read %d failed to queue: %s\n", i, ioret(r));
      g_stop = 1;
      break;
    }
  }
  while (!g_stop) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, false);
  (*g_if_in)->AbortPipe(g_if_in, g_pipe_in);
  (*g_if_out)->AbortPipe(g_if_out, g_pipe_out);
  for (int k = 0; k < 50 && (g_in_live > 0 || g_out_live > 0); k++)   // let the aborted transfers come back
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
  CFRunLoopRemoveSource(rl, g_src_in, kCFRunLoopDefaultMode);
  CFRunLoopRemoveSource(rl, g_src_out, kCFRunLoopDefaultMode);
  return NULL;
}

static void iokit_teardown(void) {
  Intf ifs[2] = {g_if_in, g_if_out};
  for (int i = 0; i < 2; i++)
    if (ifs[i]) (*ifs[i])->USBInterfaceClose(ifs[i]), (*ifs[i])->Release(ifs[i]);
}

int main(int argc, char **argv) {
  static const struct Transport tr = {"IOKit (IOUSBInterfaceInterface942, own run loop)", iokit_setup, iokit_thread,
                                      iokit_teardown};
  return probe_main(argc, argv, &tr);
}
