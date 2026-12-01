// mac/shim/circle/koptions.h - the Pi's cmdline.txt options: none on the Mac, every option at its default
#pragma once
class CKernelOptions {
 public:
  static CKernelOptions* Get() { static CKernelOptions o; return &o; }
  unsigned GetAppOptionDecimal(const char* name, unsigned def) { (void)name; return def; }
};
