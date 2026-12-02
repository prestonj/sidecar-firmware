// mac/rt.h - the Mac's clock and its real-time thread policy, shared by the engine's threads (docs/macos-port.md).
#pragma once
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

namespace mac {

inline uint64_t ticks_per_us_x1000() {   // Mach ticks per microsecond, x1000
  static mach_timebase_info_data_t tb;
  if (!tb.denom) mach_timebase_info(&tb);
  return 1000000ull * tb.denom / tb.numer;
}
inline int64_t now_us() { return (int64_t)(mach_absolute_time() * 1000 / ticks_per_us_x1000()); }
inline uint64_t us_to_ticks(double us) { return (uint64_t)(us * ticks_per_us_x1000() / 1000.0); }

// The Mach time-constraint policy (CoreAudio's IO threads use it) on the calling thread: the first of the requests
// the kernel accepts, tightest first. The kernel refuses a computation below its minimum real-time quantum (30 us
// was refused by the USB probes). Writes what it got into msg.
inline bool request_rt(const double (*tries)[3], int n, char* msg, int cap) {
  kern_return_t kr = KERN_FAILURE;
  for (int i = 0; i < n; i++) {
    thread_time_constraint_policy_data_t p = {(uint32_t)us_to_ticks(tries[i][0]), (uint32_t)us_to_ticks(tries[i][1]),
                                              (uint32_t)us_to_ticks(tries[i][2]), 1};
    kr = thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&p,
                           THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    if (kr == KERN_SUCCESS) {
      snprintf(msg, cap, "real-time (period %.0f us, computation %.0f us)", tries[i][0], tries[i][1]);
      return true;
    }
  }
  snprintf(msg, cap, "real-time REFUSED (%s)", mach_error_string(kr));
  return false;
}

// Is a thread running real-time right now? The scheduler's view, not the request: when the kernel demotes a
// time-constraint thread that overran (its real-time fail-safe), the thread runs timeshare for a while although its
// policy stays set, and THREAD_BASIC_INFO's policy says so (POLICY_TIMESHARE). -1: could not ask.
inline int thread_running_rt(mach_port_t t) {
  if (t == MACH_PORT_NULL) return -1;
  thread_basic_info_data_t bi;
  mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
  if (thread_info(t, THREAD_BASIC_INFO, (thread_info_t)&bi, &n) != KERN_SUCCESS) return -1;
  return bi.policy != POLICY_TIMESHARE;
}

// The USB thread: one Overbridge block (145.8 us) as the period, as ob_probe_iokit measured clean for 10 minutes.
inline bool request_rt_block(char* msg, int cap) {
  static const double t[][3] = {{145.8, 100, 145.8}, {500, 250, 500}, {1333, 500, 1333}};
  return request_rt(t, 3, msg, cap);
}
// The engine thread: renders 12-frame blocks (250 us each) to a FIFO target of a few ms, and sleeps between passes.
inline bool request_rt_engine(char* msg, int cap) {
  static const double t[][3] = {{1333, 700, 1333}, {2667, 1300, 2667}, {5333, 2600, 5333}};
  return request_rt(t, 3, msg, cap);
}

}  // namespace mac
