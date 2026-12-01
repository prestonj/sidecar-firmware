// mac/shim/circle/logger.h - CLogger's Write into sidecar-mac's log (shim_mac.cpp)
#pragma once
enum TLogSeverity { LogPanic, LogError, LogWarning, LogNotice, LogDebug };
class CLogger {
 public:
  static CLogger* Get() { static CLogger l; return &l; }
  void Write(const char* source, TLogSeverity sev, const char* fmt, ...) __attribute__((format(printf, 4, 5)));
};
