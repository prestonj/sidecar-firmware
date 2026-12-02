// mac/shim/shim_mac.cpp - what rec_pi.cpp (compiled unchanged) needs from Circle and from Pi files the Mac does not
// build: Circle's logger, timer and string, the Pi's integer printf, and a stub for each Pi part the Mac has none of
// (docs/macos-port.md "Deltas from the Pi"). bridge.cpp itself is linked (mac/Makefile).
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <string>

#include "circle/logger.h"
#include "circle/string.h"
#include "circle/timer.h"
#include "../rt.h"

#include "fsweb.h"
#include "stor_pi.h"

void (*shim_log_sink)(const char* line, int n) = nullptr;   // sidecar-mac's log (rec_mac.cpp sets it)

// ---- Circle
void CLogger::Write(const char* source, TLogSeverity sev, const char* fmt, ...) {
  char b[512];
  int k = snprintf(b, sizeof b, "%s%s: ", sev <= LogError ? "error: " : sev == LogWarning ? "warning: " : "", source);
  va_list ap;
  va_start(ap, fmt);
  if (k > 0 && k < (int)sizeof b) k += vsnprintf(b + k, sizeof b - k, fmt, ap);
  va_end(ap);
  if (k > (int)sizeof b - 2) k = (int)sizeof b - 2;
  b[k++] = '\n';
  b[k] = 0;
  if (shim_log_sink) shim_log_sink(b, k);
  else fputs(b, stderr);
}
unsigned CTimer::GetClockTicks() { return (unsigned)mac::now_us(); }
unsigned CTimer::GetUniversalTime() { return (unsigned)time(nullptr); }
unsigned CTimer::GetLocalTime() {
  time_t t = time(nullptr);
  struct tm l;
  localtime_r(&t, &l);
  return (unsigned)(t + l.tm_gmtoff);
}
void CString::Format(const char* fmt, ...) {
  char b[4096];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  s_ = b;
}

// ---- the Pi's integer printf (pi/engine/core_port.h, which recorder.cpp and rec_play.cpp include): the C library's
extern "C" int core_vsnprintf(char* out, size_t n, const char* fmt, va_list ap) { return vsnprintf(out, n, fmt, ap); }
extern "C" int core_snprintf(char* out, size_t n, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int k = vsnprintf(out, n, fmt, ap);
  va_end(ap);
  return k;
}

// ---- stubs: Pi parts the Mac has none of
namespace stor_pi {
void Transport(u8) {}   // the storage bench (stor=bench): not on the Mac
}
namespace fsweb {
bool live_take(const char*, const char*) { return false; }   // the web page's /fs: not on the Mac (rec_pi::TakeBusy is its only caller)
}
