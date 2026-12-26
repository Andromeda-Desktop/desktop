#pragma once

#include <dlfcn.h>

#include <cstddef>
#include <cstring>

#ifdef __GLIBC__
#include <malloc.h>
#endif

// Hands free heap pages back to the OS (C12), on Linux. Under jemalloc (linked by the compositor, preloaded by the
// shell launcher) it purges every arena; mallctl is looked up because a preloaded jemalloc's static TLS cannot load
// through dlopen. Else glibc malloc_trim. andromeda-ui code calls sys::releaseFreeHeap, which uses this.
namespace heap {

  // Returns 0 or the jemalloc purge error.
  inline int releaseFree() {
    using Mallctl = int (*)(const char*, void*, std::size_t*, void*, std::size_t);
    if (void* symbol = dlsym(RTLD_DEFAULT, "mallctl"); symbol != nullptr) {
      Mallctl mallctl = nullptr;
      std::memcpy(&mallctl, &symbol, sizeof(mallctl));
      // 4096 is MALLCTL_ARENAS_ALL: every arena.
      return mallctl("arena.4096.purge", nullptr, nullptr, nullptr, 0);
    }
#ifdef __GLIBC__
    malloc_trim(0);
#endif
    return 0;
  }

  // Blocks of 4 MB and more (decoded pictures, terminal history) go back to the OS when freed. glibc otherwise raises
  // its threshold to the largest block freed, up to 32 MB, and its heaps keep such blocks. Call before threads start.
  inline void unmapLargeBlocks() {
#ifdef __GLIBC__
    mallopt(M_MMAP_THRESHOLD, 4 << 20);
#endif
  }

} // namespace heap
