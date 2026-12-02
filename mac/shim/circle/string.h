// mac/shim/circle/string.h - CString: Format and Append (rec_pi.cpp's /status JSON)
#pragma once
#include <string>
#include "types.h"   // (Circle's string.h brings its types along)
class CString {
 public:
  CString() {}
  CString(const char* s) : s_(s ? s : "") {}
  void Format(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
  void Append(const char* s) { s_ += s ? s : ""; }
  void Append(const CString& o) { s_ += o.s_; }
  operator const char*() const { return s_.c_str(); }
  size_t GetLength() const { return s_.size(); }
 private:
  std::string s_;
};
