// mac/shim/circle/memory.h - CMemorySystem as rec_pi.cpp asks it: the heaps' free space (the recorder sizes its ring
// from it, recorder.h recbuf_mb) and an aligned allocation. The Mac reports a Pi 4 / 4 GB board's figures, so the ring
// is what such a Pi gets (256 MB).
#pragma once
#include <stdlib.h>
#include "types.h"
enum { HEAP_LOW = 0, HEAP_HIGH = 1, HEAP_ANY = 2, HEAP_DMA30 = 3 };
class CMemorySystem {
 public:
  static CMemorySystem* Get() { static CMemorySystem m; return &m; }
  size_t GetHeapFreeSpace(int heap) { (void)heap; return (size_t)1024 << 20; }
  static void* HeapAllocate(size_t size, int heap) {
    (void)heap;
    void* p = nullptr;
    return posix_memalign(&p, 64, size) == 0 ? p : nullptr;
  }
};
