// mac/shim/shim_mac.cpp - what rec_pi.cpp (compiled unchanged) needs from Circle and from Pi files the Mac does not
// build. Each Pi function here is either a copy of bridge.cpp's (bridge.cpp itself pulls in the Pi's kernel) or a stub
// for a Pi part the Mac has none of; docs/macos-port.md "Deltas from the Pi" lists them.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <string>

#include "circle/logger.h"
#include "circle/string.h"
#include "circle/timer.h"
#include "../rt.h"

#include "bridge.h"        // pi/engine: RuiRec, RuiPlay and the declarations copied below
#include "bundle_pi.h"
#include "fsweb.h"
#include "stor_pi.h"
#include "msamp/cardq.h"
#include "pool/pool.h"
#include "samp/sampler.h"
#include "ui/extra.h"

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
namespace bundle_pi {
void transport(uint8_t) {}   // project bundles: not on the Mac yet
}
namespace fsweb {
bool live_take(const char*, const char*) { return false; }   // the web page's /fs: not on the Mac (rec_pi::TakeBusy is its only caller)
}

// ---- copies of pi/engine/bridge.cpp's (unchanged bodies)
namespace bridge {
bool card_busy() { return core::cardq::busy(); }
const char* project() { return core::project; }
void samp_transport(uint8_t st) { core::samp::transport(st); }
void rui_rec(const RuiRec& r) {
  core::ui::RecInfo i = {};
  i.state = (uint8_t)r.state, i.secs = r.secs, i.free_mb = r.free_mb, i.total_mb = r.total_mb, i.need_kbps = r.need_kbps;
  i.in_mask = (uint16_t)r.in_mask;
  i.ch_select = r.ch_select != 0;
  memcpy(i.take, r.take, sizeof i.take);
  memcpy(i.error, r.error, sizeof i.error);
  core::ui::remote_rec(i);
}
int rui_rec_take() { return core::ui::remote_rec_take(); }
unsigned rui_rec_toggles() { return core::ui::remote_rec_toggles(); }
void rui_play(const RuiPlay& p) {
  core::ui::PlayInfo i = {};
  i.state = (uint8_t)p.state, i.level = (uint8_t)p.level, i.ch_i = (uint8_t)p.ch_i, i.channels = (uint8_t)p.channels;
  i.take_i = (uint8_t)p.take_i, i.takes = (uint8_t)(p.takes > 255 ? 255 : p.takes), i.pos_ms = p.pos_ms, i.len_ms = p.len_ms;
  memcpy(i.take, p.take, sizeof i.take);
  memcpy(i.channel, p.channel, sizeof i.channel);
  memcpy(i.error, p.error, sizeof i.error);
  core::ui::remote_play(i);
}
bool rui_play_take(int* toggle, int* channel, int* take, int* level) {
  core::ui::PlayInput in;
  bool any = core::ui::remote_play_take(&in);
  *toggle = in.toggle, *channel = in.channel, *take = in.take, *level = in.level;
  return any;
}
}  // namespace bridge
