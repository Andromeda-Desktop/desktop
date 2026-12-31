#pragma once

#include <dlfcn.h>

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>

#ifdef __GLIBC__
#include <malloc.h>
#endif
#ifdef __linux__
#include <sys/prctl.h>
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
      // Flush this thread's tcache into its arena before purging every arena (4096 = MALLCTL_ARENAS_ALL).
      (void)mallctl("thread.tcache.flush", nullptr, nullptr, nullptr, 0);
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

  // Transparent huge pages off for a whole process. Where the system sets them to `always`, the first touch of a sparse
  // 2 MiB block (jemalloc's page tables, a driver's arena) keeps all of it, and khugepaged fills the gaps of the heap and
  // of the program's code later. The kernel hands the setting to every child and keeps it across exec, so programs the
  // process starts get it undone: a forked child calls allowHugePagesInChild, posix_spawn and GIO run inside a
  // HugePagesForChild.
  struct SmallPages {
    static constexpr const char* kEnv = "ANDROMEDA_SMALL_PAGES";
    std::mutex mutex;
    bool on = false;
    int childStarts = 0;
  };
  inline SmallPages& smallPages() {
    static SmallPages state;
    return state;
  }

  inline void setHugePagesOff([[maybe_unused]] bool off) {
#ifdef __linux__
    prctl(PR_SET_THP_DISABLE, off ? 1 : 0, 0, 0, 0);
#endif
  }

  // Early in main, before an exec into the image that stays: memory touched before it keeps its huge pages. A process
  // that has them off already leaves its children alone.
  inline void refuseHugePages() {
#ifdef __linux__
    if (prctl(PR_GET_THP_DISABLE, 0, 0, 0, 0) == 0) {
      setHugePagesOff(true);
      setenv(SmallPages::kEnv, "1", 1);
    }
#endif
  }

  // In the image that stays, before it starts any program or thread: takes over what refuseHugePages set.
  inline void adoptSmallPages() {
#ifdef __linux__
    smallPages().on = std::getenv(SmallPages::kEnv) != nullptr && prctl(PR_GET_THP_DISABLE, 0, 0, 0, 0) == 1;
    unsetenv(SmallPages::kEnv);
#endif
  }

  // Between fork and exec. Async-signal-safe.
  inline void allowHugePagesInChild() {
    if (smallPages().on) {
      setHugePagesOff(false);
    }
  }

  class HugePagesForChild {
  public:
    HugePagesForChild() : m_active(smallPages().on) {
      if (m_active) {
        const std::lock_guard lock(smallPages().mutex);
        if (smallPages().childStarts++ == 0) {
          setHugePagesOff(false);
        }
      }
    }
    ~HugePagesForChild() {
      if (m_active) {
        const std::lock_guard lock(smallPages().mutex);
        if (--smallPages().childStarts == 0) {
          setHugePagesOff(true);
        }
      }
    }
    HugePagesForChild(HugePagesForChild&& other) noexcept : m_active(std::exchange(other.m_active, false)) {}
    HugePagesForChild& operator=(HugePagesForChild&& other) noexcept {
      std::swap(m_active, other.m_active);
      return *this;
    }

  private:
    bool m_active;
  };

} // namespace heap
