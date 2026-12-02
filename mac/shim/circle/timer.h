// mac/shim/circle/timer.h - CTimer as rec_pi.cpp uses it: a microsecond tick (32 bits, wrapping, as Circle's), the wall
// clock. The Mac's own clock is the wall clock: SetTime changes nothing and says so (false), the zone is kept.
#pragma once
#include "types.h"
class CTimer {
 public:
  static CTimer* Get() { static CTimer t; return &t; }
  static unsigned GetClockTicks();   // microseconds (shim_mac.cpp)
  unsigned GetUniversalTime();
  unsigned GetLocalTime();
  int GetTimeZone() const { return zone_; }
  boolean SetTimeZone(int minutes) { zone_ = minutes; return TRUE; }
  boolean SetTime(unsigned seconds, boolean local) { (void)seconds, (void)local; return FALSE; }
 private:
  int zone_ = 0;
};
