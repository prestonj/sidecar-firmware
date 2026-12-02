// mac/shim/circle/alloc.h - memalign (Circle's) from posix_memalign
#pragma once
#include <stdlib.h>
inline void* memalign(size_t align, size_t size) {
  void* p = nullptr;
  return posix_memalign(&p, align < sizeof(void*) ? sizeof(void*) : align, size) == 0 ? p : nullptr;
}
