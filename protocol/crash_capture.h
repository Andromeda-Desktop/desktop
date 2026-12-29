#pragma once

// Crash capture shared by the compositor and the shell (through andromeda-ui's logger): a fixed ring of the last log
// lines and a fatal-signal handler. The handler writes <XDG_STATE_HOME>/andromeda/crashes/<component>-<UTC time>-<pid>.txt
// (format read by `andromeda debug crashes`), prints its path to stderr, and re-raises so systemd-coredump still gets
// the core; with Core::Skip it gets nothing, or only the journal entry when there is no report. Header-only: each binary
// or dlopen module that includes it owns one ring and one handler.
// Frames are raw `module+offset`, and each module comes with the build ID of the file that ran, which may be another one
// by the time somebody reads the report; symbolization happens later, never in the handler (tools/trace-report.py).

#include "xdg_dirs.h"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cxxabi.h>
#include <dlfcn.h>
#include <elf.h>
#include <exception>
#include <execinfo.h>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <sys/mman.h>
#include <sys/resource.h>
#include <typeinfo>
#include <ucontext.h>
#include <unistd.h>

namespace andromeda::crash {

  constexpr std::size_t kRingLines = 200;
  constexpr std::size_t kLineBytes = 240;
  constexpr int kMaxFrames = 64;
  constexpr std::size_t kModulePathBytes = 256;

  // Skip: the process ends without waiting for systemd-coredump, so its unit restarts sooner.
  // ANDROMEDA_CORE_DUMPS=1 in its environment keeps the core all the same.
  enum class Core : std::uint8_t { Keep, Skip };

  namespace detail {

    // `seq` is the line's index + 1 once complete, 0 while a writer fills it; the handler skips incomplete slots.
    struct Slot {
      std::atomic<std::uint64_t> seq{0};
      std::uint32_t length = 0;
      char text[kLineBytes];
    };

    inline Slot gRing[kRingLines];
    inline std::atomic<std::uint64_t> gNext{0};
    inline char gComponent[64];
    inline char gVersion[160];
    // Empty when no crash directory is writable: the handler still runs and re-raises, without a file.
    inline char gDir[512];
    alignas(16) inline char gAltStack[64 * 1024];
    constexpr std::size_t kThreadStackBytes = 64 * 1024;
    inline std::size_t gPageSize = 4096;
    inline bool gSkipCore = false;
    inline bool gReported = false;
    // The thread id of the one thread writing the report, 0 before a fatal signal.
    inline std::atomic<pid_t> gClaimedBy{0};
    // Handler scratch: static, not on the alternate stack.
    inline char gModules[kMaxFrames][kModulePathBytes];
    inline std::uintptr_t gOffsets[kMaxFrames];
    // Where the start of the frame's module is mapped, 0 when unknown.
    inline std::uintptr_t gBases[kMaxFrames];
    // Why the process aborts: the uncaught exception, set before the signal. glibc keeps the text of a failed assert() or
    // a heap check in its own __abort_msg.
    inline char gReason[1024];
    struct AbortMessage {
      unsigned int size;
      char text[1];
    };
    inline AbortMessage** gAbortMessage = nullptr;
    inline std::terminate_handler gPreviousTerminate = nullptr;
    inline constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};

    inline void copyString(char* dst, std::size_t size, std::string_view src) noexcept {
      const std::size_t n = src.size() < size - 1 ? src.size() : size - 1;
      std::memcpy(dst, src.data(), n);
      dst[n] = '\0';
    }

    // Async-signal-safe buffered writer: write(2) only.
    struct Out {
      int fd;
      char buf[1024];
      std::size_t used = 0;

      void flush() noexcept {
        std::size_t done = 0;
        while (done < used) {
          const ssize_t n = ::write(fd, buf + done, used - done);
          if (n < 0 && errno == EINTR) {
            continue;
          }
          if (n <= 0) {
            break;
          }
          done += static_cast<std::size_t>(n);
        }
        used = 0;
      }
      void put(const char* s, std::size_t n) noexcept {
        while (n > 0) {
          if (used == sizeof(buf)) {
            flush();
          }
          const std::size_t take = n < sizeof(buf) - used ? n : sizeof(buf) - used;
          std::memcpy(buf + used, s, take);
          used += take;
          s += take;
          n -= take;
        }
      }
      void str(const char* s) noexcept { put(s, std::strlen(s)); }
      void dec(std::uint64_t v, int width = 0) noexcept {
        char tmp[24];
        int i = 0;
        do {
          tmp[i++] = static_cast<char>('0' + v % 10);
          v /= 10;
        } while (v != 0);
        while (i < width) {
          tmp[i++] = '0';
        }
        while (i > 0) {
          put(&tmp[--i], 1);
        }
      }
      void hex(std::uint64_t v) noexcept {
        char tmp[18];
        int i = 0;
        do {
          tmp[i++] = "0123456789abcdef"[v & 0xF];
          v >>= 4;
        } while (v != 0);
        put("0x", 2);
        while (i > 0) {
          put(&tmp[--i], 1);
        }
      }
    };

    // Days since 1970-01-01 to a civil date (Howard Hinnant's algorithm); gmtime_r is not async-signal-safe.
    inline void civilFromDays(std::int64_t z, int& y, unsigned& m, unsigned& d) noexcept {
      z += 719468;
      const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
      const auto doe = static_cast<unsigned>(z - era * 146097);
      const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
      const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
      const unsigned mp = (5 * doy + 2) / 153;
      d = doy - (153 * mp + 2) / 5 + 1;
      m = mp < 10 ? mp + 3 : mp - 9;
      y = static_cast<int>(yoe + era * 400) + (m <= 2 ? 1 : 0);
    }

    // `basic`: 20261112T101500Z (file names); else 2026-11-12T10:15:00Z.
    inline void putTime(Out& out, std::time_t t, bool basic) noexcept {
      int y = 0;
      unsigned m = 0;
      unsigned d = 0;
      civilFromDays(t / 86400, y, m, d);
      const auto secs = static_cast<std::uint64_t>(t % 86400);
      out.dec(static_cast<std::uint64_t>(y), 4);
      if (!basic) {
        out.put("-", 1);
      }
      out.dec(m, 2);
      if (!basic) {
        out.put("-", 1);
      }
      out.dec(d, 2);
      out.put("T", 1);
      out.dec(secs / 3600, 2);
      if (!basic) {
        out.put(":", 1);
      }
      out.dec(secs / 60 % 60, 2);
      if (!basic) {
        out.put(":", 1);
      }
      out.dec(secs % 60, 2);
      out.put("Z", 1);
    }

    inline const char* signalName(int sig) noexcept {
      switch (sig) {
      case SIGSEGV:
        return "SIGSEGV";
      case SIGBUS:
        return "SIGBUS";
      case SIGILL:
        return "SIGILL";
      case SIGFPE:
        return "SIGFPE";
      case SIGABRT:
        return "SIGABRT";
      default:
        return "SIG?";
      }
    }

    inline std::uintptr_t contextPc(void* context) noexcept {
      if (context == nullptr) {
        return 0;
      }
      [[maybe_unused]] const auto* uc = static_cast<const ucontext_t*>(context);
#if defined(__x86_64__)
      return static_cast<std::uintptr_t>(uc->uc_mcontext.gregs[REG_RIP]);
#elif defined(__aarch64__)
      return static_cast<std::uintptr_t>(uc->uc_mcontext.pc);
#else
      return 0;
#endif
    }

    inline bool parseHex(const char*& p, const char* end, std::uintptr_t& v) noexcept {
      v = 0;
      const char* start = p;
      while (p < end) {
        const char c = *p;
        unsigned digit = 0;
        if (c >= '0' && c <= '9') {
          digit = static_cast<unsigned>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
          digit = static_cast<unsigned>(c - 'a' + 10);
        } else {
          break;
        }
        v = v << 4 | digit;
        ++p;
      }
      return p != start;
    }

    struct Mapping {
      std::uintptr_t start = 0;
      std::uintptr_t stop = 0;
      std::uintptr_t offset = 0;
      bool isPrivate = false;
      // Empty for memory without a file or a name.
      std::string_view path;
    };

    // One /proc/self/maps line: "start-end perms offset dev inode   path".
    inline bool parseMapping(const char* line, std::size_t length, Mapping& mapping) noexcept {
      const char* p = line;
      const char* end = line + length;
      if (!parseHex(p, end, mapping.start) || p >= end || *p++ != '-' || !parseHex(p, end, mapping.stop)) {
        return false;
      }
      for (int field = 0; field < 4 && p < end; ++field) {
        while (p < end && *p == ' ') {
          ++p;
        }
        if (field == 0) {
          mapping.isPrivate = end - p >= 4 && p[3] == 'p';
        } else if (field == 1) {
          parseHex(p, end, mapping.offset);
        }
        while (p < end && *p != ' ') {
          ++p;
        }
      }
      while (p < end && *p == ' ') {
        ++p;
      }
      mapping.path = std::string_view(p, static_cast<std::size_t>(end - p));
      return true;
    }

    inline void forEachMapping(auto&& visit) noexcept {
      const int fd = ::open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
      if (fd < 0) {
        return;
      }
      static char chunk[4096];
      static char line[1024];
      std::size_t lineLength = 0;
      for (;;) {
        const ssize_t n = ::read(fd, chunk, sizeof(chunk));
        if (n < 0 && errno == EINTR) {
          continue;
        }
        if (n <= 0) {
          break;
        }
        for (ssize_t i = 0; i < n; ++i) {
          if (chunk[i] == '\n') {
            if (Mapping mapping; parseMapping(line, lineLength, mapping)) {
              visit(mapping);
            }
            lineLength = 0;
          } else if (lineLength < sizeof(line)) {
            line[lineLength++] = chunk[i];
          }
        }
      }
      ::close(fd);
    }

    inline void resolveModules(void* const* frames, int count) noexcept {
      for (int i = 0; i < count; ++i) {
        gModules[i][0] = '\0';
        gOffsets[i] = 0;
        gBases[i] = 0;
      }
      static char basePath[kModulePathBytes];
      basePath[0] = '\0';
      std::uintptr_t base = 0;
      forEachMapping([&](const Mapping& mapping) {
        if (mapping.path.empty()) {
          return;
        }
        if (mapping.offset == 0) {
          copyString(basePath, sizeof(basePath), mapping.path);
          base = mapping.start;
        }
        const bool sameModule = mapping.path == basePath;
        for (int i = 0; i < count; ++i) {
          const auto addr = reinterpret_cast<std::uintptr_t>(frames[i]);
          if (addr >= mapping.start && addr < mapping.stop && gModules[i][0] == '\0') {
            copyString(gModules[i], kModulePathBytes, mapping.path);
            gOffsets[i] = sameModule ? addr - base : addr - mapping.start + mapping.offset;
            gBases[i] = sameModule ? base : 0;
          }
        }
      });
    }

    // Keeps memory without content (allocator reserves, the unused part of thread stacks) out of the core. The kernel
    // writes such pages as zeros, often many times the memory in use, and the process stays until the core is stored.
    inline void leaveUnusedMemoryOut() noexcept {
      constexpr std::uint64_t kPresentOrSwapped = std::uint64_t{3} << 62;
      constexpr std::size_t kLeastRun = 1024 * 1024;
      // Other threads still run: a stack may grow by this much before the kernel stops them.
      constexpr std::size_t kMargin = 64 * 1024;
      const int pagemap = ::open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
      if (pagemap < 0) {
        return;
      }
      forEachMapping([pagemap](const Mapping& mapping) {
        if (!mapping.isPrivate || mapping.stop - mapping.start < kLeastRun
            || !(mapping.path.empty() || mapping.path == "[heap]" || mapping.path.starts_with("[anon:"))) {
          return;
        }
        static std::uint64_t pages[4096];
        std::uintptr_t unusedFrom = mapping.start;
        const auto endRun = [&unusedFrom](std::uintptr_t end) {
          const std::size_t length = end - unusedFrom;
          if (length >= kLeastRun) {
            (void)::madvise(reinterpret_cast<void*>(unusedFrom + kMargin), length - 2 * kMargin, MADV_DONTDUMP);
          }
        };
        for (std::uintptr_t at = mapping.start; at < mapping.stop;) {
          const std::size_t wanted = std::min((mapping.stop - at) / gPageSize, std::size(pages));
          const ssize_t n =
              ::pread(pagemap, pages, wanted * sizeof(pages[0]), static_cast<off_t>(at / gPageSize * sizeof(pages[0])));
          if (n < static_cast<ssize_t>(sizeof(pages[0]))) {
            return;
          }
          for (std::size_t i = 0; i < static_cast<std::size_t>(n) / sizeof(pages[0]); ++i, at += gPageSize) {
            if ((pages[i] & kPresentOrSwapped) != 0) {
              endRun(at);
              unusedFrom = at + gPageSize;
            }
          }
        }
        endRun(mapping.stop);
      });
      ::close(pagemap);
    }

    // Writes "<module> <build ID>" for each module of the last resolveModules(). Through /proc/self/mem: a page that
    // cannot be read is an error there, not a second fault.
    inline void putBuildIds(auto& out, int count) noexcept {
      const int mem = ::open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
      if (mem < 0) {
        return;
      }
      const auto readAt = [mem](std::uintptr_t address, void* to, std::size_t size) {
        return ::pread(mem, to, size, static_cast<off_t>(address)) == static_cast<ssize_t>(size);
      };
      for (int i = 0; i < count; ++i) {
        bool seen = gBases[i] == 0;
        for (int j = 0; j < i && !seen; ++j) {
          seen = gBases[j] == gBases[i];
        }
        Elf64_Ehdr header;
        if (seen || !readAt(gBases[i], &header, sizeof(header)) || std::memcmp(header.e_ident, ELFMAG, SELFMAG) != 0
            || header.e_ident[EI_CLASS] != ELFCLASS64) {
          continue;
        }
        bool found = false;
        for (int p = 0; p < header.e_phnum && !found; ++p) {
          Elf64_Phdr segment;
          const std::uintptr_t entry = header.e_phoff + static_cast<std::uintptr_t>(p) * sizeof(segment);
          if (!readAt(gBases[i] + entry, &segment, sizeof(segment))) {
            break;
          }
          // The notes lie in the first mapping of the file, where address and file offset agree.
          for (std::uintptr_t at = segment.p_offset; segment.p_type == PT_NOTE && !found;) {
            Elf64_Nhdr note;
            char name[4];
            unsigned char id[64];
            if (at + sizeof(note) > segment.p_offset + segment.p_filesz
                || !readAt(gBases[i] + at, &note, sizeof(note))) {
              break;
            }
            const std::uintptr_t content = at + sizeof(note) + ((note.n_namesz + 3U) & ~3U);
            if (note.n_type == NT_GNU_BUILD_ID && note.n_namesz == sizeof(name) && note.n_descsz <= sizeof(id)
                && readAt(gBases[i] + at + sizeof(note), name, sizeof(name)) && std::memcmp(name, ELF_NOTE_GNU, 4) == 0
                && readAt(gBases[i] + content, id, note.n_descsz)) {
              out.str(gModules[i]);
              out.put(" ", 1);
              for (std::uint32_t b = 0; b < note.n_descsz; ++b) {
                out.put(&"0123456789abcdef"[id[b] >> 4], 1);
                out.put(&"0123456789abcdef"[id[b] & 0xF], 1);
              }
              out.put("\n", 1);
              found = true;
            }
            at = content + ((note.n_descsz + 3U) & ~3U);
          }
        }
      }
      ::close(mem);
    }

    inline void resetAndRaise(int sig) noexcept {
      // Here and not in the unit: apps started by this process would inherit the limit.
      if (rlimit core{}; gSkipCore && ::getrlimit(RLIMIT_CORE, &core) == 0) {
        // At 1 the kernel does not start systemd-coredump at all; at 0 it starts and stores no core.
        core.rlim_cur = gReported ? 1 : 0;
        (void)::setrlimit(RLIMIT_CORE, &core);
      }
      struct sigaction fallback{};
      fallback.sa_handler = SIG_DFL;
      sigemptyset(&fallback.sa_mask);
      (void)::sigaction(sig, &fallback, nullptr);
      // The signal stays blocked while the handler runs; it arrives with the default action when the handler returns.
      ::raise(sig);
    }

    // The text as one line of the report.
    inline void putLine(Out& out, const char* text, std::size_t length) noexcept {
      while (length > 0 && (text[length - 1] == '\n' || text[length - 1] == '\0')) {
        --length;
      }
      for (std::size_t i = 0; i < length && text[i] != '\0'; ++i) {
        out.put(text[i] == '\n' || text[i] == '\r' ? " " : &text[i], 1);
      }
      out.put("\n", 1);
    }

    inline void putReason(Out& out) noexcept {
      const AbortMessage* abort = gAbortMessage != nullptr ? *gAbortMessage : nullptr;
      if (gReason[0] == '\0' && abort == nullptr) {
        return;
      }
      out.str("message: ");
      if (gReason[0] != '\0') {
        putLine(out, gReason, std::strlen(gReason));
      } else {
        constexpr std::size_t kMost = 1024;
        putLine(out, abort->text, abort->size < kMost ? abort->size : kMost);
      }
    }

    // An exception nobody caught: its type and text are gone once the process aborts.
    [[noreturn]] inline void onTerminate() {
      if (gReason[0] == '\0') {
        const std::type_info* type = abi::__cxa_current_exception_type();
        int status = 0;
        char* name = type != nullptr ? abi::__cxa_demangle(type->name(), nullptr, nullptr, &status) : nullptr;
        std::string reason = type == nullptr ? "std::terminate() without an exception"
                                             : "uncaught " + std::string(name != nullptr ? name : type->name());
        std::free(name);
        try {
          if (type != nullptr) {
            std::rethrow_exception(std::current_exception());
          }
        } catch (const std::exception& e) {
          // A file error names the user's file, and a JSON error quotes from it.
          const std::string_view what = e.what();
          const std::size_t shown = std::min(what.find('/'), what.find("last read: "));
          reason += ": " + std::string(what.substr(0, shown)) + (shown < what.size() ? "…" : "");
        } catch (...) {
        }
        copyString(gReason, sizeof(gReason), reason);
      }
      if (gPreviousTerminate != nullptr) {
        gPreviousTerminate();
      }
      std::abort();
    }

    inline void onFatalSignal(int sig, siginfo_t* info, void* context) {
      const int savedErrno = errno;
      const pid_t self = ::gettid();
      pid_t expected = 0;
      if (!gClaimedBy.compare_exchange_strong(expected, self)) {
        if (expected == self) {
          // A second fatal signal inside this thread's own report: give up on the report.
          resetAndRaise(sig);
          return;
        }
        // Another thread writes the report; its re-raise ends the process.
        sigset_t none;
        sigemptyset(&none);
        for (;;) {
          ::sigsuspend(&none);
        }
      }
      void* frames[kMaxFrames];
      int count = ::backtrace(frames, kMaxFrames);
      // Drop the handler and the kernel's signal frame: start at the faulting instruction when the unwinder found it.
      if (const std::uintptr_t pc = contextPc(context); pc != 0) {
        for (int i = 0; i < count; ++i) {
          if (reinterpret_cast<std::uintptr_t>(frames[i]) == pc) {
            std::memmove(frames, frames + i, static_cast<std::size_t>(count - i) * sizeof(void*));
            count -= i;
            break;
          }
        }
      }
      resolveModules(frames, count);

      timespec now{};
      ::clock_gettime(CLOCK_REALTIME, &now);
      const auto pid = static_cast<std::uint64_t>(::getpid());

      Out pathOut{.fd = -1, .buf = {}, .used = 0};
      pathOut.str(gDir);
      pathOut.put("/", 1);
      pathOut.str(gComponent);
      pathOut.put("-", 1);
      putTime(pathOut, now.tv_sec, true);
      pathOut.put("-", 1);
      pathOut.dec(pid);
      pathOut.str(".txt");
      char path[sizeof(pathOut.buf) + 1];
      const std::size_t pathLength = pathOut.used < sizeof(pathOut.buf) ? pathOut.used : sizeof(pathOut.buf) - 1;
      std::memcpy(path, pathOut.buf, pathLength);
      path[pathLength] = '\0';

      const int fd = gDir[0] == '\0' ? -1 : ::open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
      if (fd >= 0) {
        Out out{.fd = fd, .buf = {}, .used = 0};
        out.str("component: ");
        out.str(gComponent);
        out.str("\nversion: ");
        out.str(gVersion);
        out.str("\npid: ");
        out.dec(pid);
        out.str("\nsignal: ");
        out.str(signalName(sig));
        out.str(" (");
        out.dec(static_cast<std::uint64_t>(sig));
        out.str(")\n");
        if (info != nullptr && (sig == SIGSEGV || sig == SIGBUS)) {
          out.str("fault_address: ");
          out.hex(reinterpret_cast<std::uintptr_t>(info->si_addr));
          out.str("\n");
        }
        out.str("time: ");
        putTime(out, now.tv_sec, false);
        out.str("\n");
        if (sig == SIGABRT) {
          putReason(out);
        }
        out.str("backtrace:\n");
        for (int i = 0; i < count; ++i) {
          out.str("#");
          out.dec(static_cast<std::uint64_t>(i));
          out.str(" ");
          out.hex(reinterpret_cast<std::uintptr_t>(frames[i]));
          out.str(" ");
          if (gModules[i][0] != '\0') {
            out.str(gModules[i]);
            out.str("+");
            out.hex(gOffsets[i]);
          } else {
            out.str("?");
          }
          out.str("\n");
        }
        out.str("modules:\n");
        putBuildIds(out, count);
        out.str("log:\n");
        const std::uint64_t next = gNext.load(std::memory_order_acquire);
        for (std::uint64_t index = next > kRingLines ? next - kRingLines : 0; index < next; ++index) {
          const Slot& slot = gRing[index % kRingLines];
          if (slot.seq.load(std::memory_order_acquire) != index + 1) {
            continue;
          }
          // Seqlock read: a logger on another thread may reuse the slot during the copy; drop the line if it did.
          static char line[kLineBytes];
          const std::uint32_t length = slot.length < kLineBytes ? slot.length : kLineBytes;
          std::memcpy(line, slot.text, length);
          std::atomic_thread_fence(std::memory_order_acquire);
          if (slot.seq.load(std::memory_order_relaxed) != index + 1) {
            continue;
          }
          out.put(line, length);
          out.put("\n", 1);
        }
        out.flush();
        gReported = ::lseek(fd, 0, SEEK_END) > 0; // not on a full disk
        ::close(fd);

        Out err{.fd = STDERR_FILENO, .buf = {}, .used = 0};
        err.str(gComponent);
        err.str(": ");
        err.str(signalName(sig));
        err.str(", crash report: ");
        err.str(path);
        err.str("\n");
        err.flush();
      }
      if (!gSkipCore) {
        leaveUnusedMemoryOut();
      }
      errno = savedErrno;
      resetAndRaise(sig);
    }

  } // namespace detail

  // Appends one line to the ring. Called by the loggers for every line at any level; never allocates.
  inline void record(char level, const char* section, std::string_view message) noexcept {
    using namespace detail;
    const std::uint64_t index = gNext.fetch_add(1, std::memory_order_relaxed);
    Slot& slot = gRing[index % kRingLines];
    slot.seq.store(0, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    timespec now{};
    ::clock_gettime(CLOCK_REALTIME, &now);
    const auto secs = static_cast<unsigned>(now.tv_sec % 86400);
    const auto ms = static_cast<unsigned>(now.tv_nsec / 1'000'000);
    char* p = slot.text;
    char* const end = slot.text + kLineBytes;
    const unsigned parts[] = {secs / 3600, secs / 60 % 60, secs % 60};
    for (int i = 0; i < 3; ++i) {
      *p++ = static_cast<char>('0' + parts[i] / 10);
      *p++ = static_cast<char>('0' + parts[i] % 10);
      *p++ = i < 2 ? ':' : '.';
    }
    *p++ = static_cast<char>('0' + ms / 100);
    *p++ = static_cast<char>('0' + ms / 10 % 10);
    *p++ = static_cast<char>('0' + ms % 10);
    *p++ = ' ';
    *p++ = level;
    *p++ = ' ';
    if (section != nullptr && section[0] != '\0') {
      *p++ = '[';
      for (const char* s = section; *s != '\0' && p < end - 3; ++s) {
        *p++ = *s;
      }
      *p++ = ']';
      *p++ = ' ';
    }
    for (const char c : message) {
      if (p == end) {
        break;
      }
      *p++ = c == '\n' || c == '\r' ? ' ' : c;
    }
    slot.length = static_cast<std::uint32_t>(p - slot.text);
    slot.seq.store(index + 1, std::memory_order_release);
  }

  // The first writable of <XDG_STATE_HOME>/andromeda/crashes, ~/.local/state/andromeda/crashes and, for the greeter
  // user whose home is /, /var/lib/andromeda-greeter/crashes (session/greetd/andromeda-greeter.tmpfiles). Creates it;
  // empty when none is writable. Once install() has chosen one, that stays the directory of this process, whatever its
  // environment says later.
  inline std::string crashDirectory() {
    if (detail::gDir[0] != '\0') {
      return detail::gDir;
    }
    std::string candidates[2];
    // HOME=/ is a system user (the greeter): it uses the greeter directory.
    if (const std::string state = xdg::stateHome(); !state.empty() && xdg::home() != "/") {
      candidates[0] = state + "/andromeda/crashes";
    }
    candidates[1] = "/var/lib/andromeda-greeter/crashes";
    for (const auto& dir : candidates) {
      std::error_code ec;
      if (!dir.empty() && (std::filesystem::create_directories(dir, ec), !ec) && ::access(dir.c_str(), W_OK) == 0) {
        return dir;
      }
    }
    return {};
  }

  // The last line of the freeze report of a process that ended itself because it hung (stall_watch.h).
  inline constexpr std::string_view kFrozenEnd = "it ended itself after ";

  // Gives the calling thread its own alternate signal stack, so a stack overflow on it still writes a report. Call at
  // the start of each long-lived thread; the stack is freed when the thread exits.
  inline void installThreadStack() {
#if !defined(__SANITIZE_ADDRESS__)
    struct ThreadStack {
      void* memory = nullptr;
      ThreadStack() {
        memory = ::mmap(nullptr, detail::kThreadStackBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (memory == MAP_FAILED) {
          memory = nullptr;
          return;
        }
        stack_t stack{};
        stack.ss_sp = memory;
        stack.ss_size = detail::kThreadStackBytes;
        (void)::sigaltstack(&stack, nullptr);
      }
      ThreadStack(const ThreadStack&) = delete;
      ThreadStack& operator=(const ThreadStack&) = delete;
      ~ThreadStack() {
        if (memory == nullptr) {
          return;
        }
        stack_t off{};
        off.ss_flags = SS_DISABLE;
        (void)::sigaltstack(&off, nullptr);
        ::munmap(memory, detail::kThreadStackBytes);
      }
    };
    thread_local ThreadStack stack;
    (void)stack;
#endif
  }

  // The name install() was given; empty before.
  inline std::string component() { return detail::gComponent; }

  // Installs the handler for SIGSEGV, SIGBUS, SIGILL, SIGFPE and SIGABRT. Call once from the main thread, which gets
  // the static alternate stack; other threads call installThreadStack(). A no-op under AddressSanitizer, whose own
  // handler reports better.
  inline void install(std::string_view component, std::string_view version, Core core = Core::Keep) {
#if defined(__SANITIZE_ADDRESS__)
    (void)component;
    (void)version;
    (void)core;
#else
    using namespace detail;
    const char* const keep = std::getenv("ANDROMEDA_CORE_DUMPS");
    gSkipCore = core == Core::Skip && (keep == nullptr || std::string_view(keep) != "1");
    copyString(gComponent, sizeof(gComponent), component);
    copyString(gVersion, sizeof(gVersion), version);
    copyString(gDir, sizeof(gDir), crashDirectory());
    gPageSize = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));

    // backtrace() loads libgcc_s on its first call, which allocates: never let that first call be the handler's.
    void* warm[2];
    (void)::backtrace(warm, 2);

    // Private to glibc: absent on another libc, and then only the text is missing.
    gAbortMessage = static_cast<AbortMessage**>(::dlvsym(RTLD_DEFAULT, "__abort_msg", "GLIBC_PRIVATE"));
    if (const std::terminate_handler previous = std::set_terminate(&onTerminate); previous != &onTerminate) {
      gPreviousTerminate = previous;
    }

    stack_t stack{};
    stack.ss_sp = gAltStack;
    stack.ss_size = sizeof(gAltStack);
    (void)::sigaltstack(&stack, nullptr);

    struct sigaction action{};
    action.sa_sigaction = &onFatalSignal;
    // No SA_RESETHAND: a second thread's fatal signal must enter the handler and wait, not kill the process mid-report.
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    for (const int sig : kSignals) {
      (void)::sigaction(sig, &action, nullptr);
    }
#endif
  }

} // namespace andromeda::crash
