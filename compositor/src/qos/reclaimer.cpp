#include "qos/reclaimer.h"

#include "core/log.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <string_view>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

namespace andromeda::qos {

  namespace {

    constexpr Logger kLog("qos");
    constexpr std::uint64_t kChunkBytes = 64ULL << 20; // a focus change stops a pass within one chunk
    constexpr int kInterruptedRetries = 3;
    constexpr std::uint64_t kMiB = 1ULL << 20;

    struct Sampled {
      ReclaimEnd status = ReclaimEnd::Done; // Done: the sample is valid
      ReclaimSample sample;
    };

    ReclaimEnd endOf(int error) {
      // A removed cgroup answers open with ENOENT and a read or write on an open file with ENODEV.
      if (error == ENOENT || error == ENODEV) {
        return ReclaimEnd::Missing;
      }
      return error == EAGAIN ? ReclaimEnd::NothingCold : ReclaimEnd::Failed;
    }

    // The whole file in `text`; 0 or the errno.
    int readFile(const std::string& path, std::string& text) {
      const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
      if (fd < 0) {
        return errno;
      }
      char buffer[4096];
      int error = 0;
      for (;;) {
        const ssize_t count = ::read(fd, buffer, sizeof(buffer));
        if (count > 0) {
          text.append(buffer, static_cast<std::size_t>(count));
        } else if (count == 0) {
          break;
        } else if (errno != EINTR) {
          error = errno;
          break;
        }
      }
      ::close(fd);
      return error;
    }

    std::optional<std::uint64_t> number(std::string_view text) {
      std::uint64_t value = 0;
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
      return error == std::errc{} && end != text.data() ? std::optional(value) : std::nullopt;
    }

    // The value of `key` in a "key value" file such as memory.stat; 0 when the file has no such line.
    std::uint64_t statValue(std::string_view stat, std::string_view key) {
      std::size_t at = 0;
      while (at < stat.size()) {
        const std::size_t end = std::min(stat.find('\n', at), stat.size());
        const std::string_view line = stat.substr(at, end - at);
        if (line.starts_with(key) && line.size() > key.size() && line[key.size()] == ' ') {
          return number(line.substr(key.size() + 1)).value_or(0);
        }
        at = end + 1;
      }
      return 0;
    }

    // memory.current in bytes; 0 or the errno in `error`.
    std::uint64_t memoryCurrent(const std::string& dir, int& error) {
      std::string text;
      error = readFile(dir + "/memory.current", text);
      return error == 0 ? number(std::string_view(text).substr(0, text.find('\n'))).value_or(0) : 0;
    }

    Sampled readSample(const std::string& dir) {
      Sampled out;
      int error = 0;
      out.sample.currentBytes = memoryCurrent(dir, error);
      std::string stat;
      if (error == 0) {
        error = readFile(dir + "/memory.stat", stat);
      }
      if (error != 0) {
        out.status = error == ENOENT || error == ENODEV ? ReclaimEnd::Missing : ReclaimEnd::Failed;
        return out;
      }
      // The kernel counts pages.
      const auto pageBytes = static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE));
      out.sample.refaultBytes = (statValue(stat, "workingset_refault_anon") + statValue(stat, "workingset_refault_file")) * pageBytes;
      return out;
    }

    // Asks the kernel to reclaim `bytes` from the cgroup: 0 or the errno.
    int writeReclaim(const std::string& dir, std::uint64_t bytes) {
      const int fd = ::open((dir + "/memory.reclaim").c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
      if (fd < 0) {
        return errno;
      }
      const std::string text = std::to_string(bytes);
      int error = 0;
      for (int tries = 0; tries <= kInterruptedRetries; ++tries) {
        // The kernel reports a short reclaim as EAGAIN and a signal as EINTR.
        if (::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size())) {
          error = 0;
          break;
        }
        error = errno;
        if (error != EINTR) {
          break;
        }
      }
      ::close(fd);
      return error;
    }

    ReclaimResult reclaimPass(
        const std::string& dir, std::uint64_t bytes, const std::shared_ptr<std::atomic<std::uint64_t>>& cancelled,
        std::uint64_t generation
    ) {
      int error = 0;
      const std::uint64_t before = memoryCurrent(dir, error);
      if (error != 0) {
        return {.end = endOf(error), .reclaimedBytes = 0};
      }
      ReclaimEnd end = ReclaimEnd::Done;
      for (std::uint64_t left = bytes; left > 0;) {
        if (cancelled->load(std::memory_order_acquire) != generation) {
          end = ReclaimEnd::Cancelled;
          break;
        }
        const std::uint64_t chunk = std::min(left, kChunkBytes);
        if (const int written = writeReclaim(dir, chunk); written != 0) {
          end = endOf(written);
          break;
        }
        left -= chunk;
      }
      const std::uint64_t after = memoryCurrent(dir, error);
      return {.end = end, .reclaimedBytes = error == 0 && before > after ? before - after : 0};
    }

  } // namespace

  Reclaimer::Reclaimer(wl_event_loop* loop, std::function<void()> changed, std::uint64_t (*clock)(), ReclaimConfig config)
      : m_plan(config), m_changed(std::move(changed)), m_clock(clock), m_worker(loop, "andro-reclaim") {}

  Reclaimer::~Reclaimer() {
    for (auto& [unit, target] : m_targets) {
      target.cancelled->fetch_add(1, std::memory_order_release);
    }
  }

  void Reclaimer::observe(
      const std::string& unit, const std::string& cgroupDir, Tier tier, bool frozen, bool onBattery, std::uint64_t nowMs
  ) {
    if (reclaimEligible(tier, frozen)) {
      m_targets[unit].dir = cgroupDir;
    }
    if (m_plan.observe(unit, tier, frozen, onBattery, nowMs)) {
      m_targets.at(unit).cancelled->fetch_add(1, std::memory_order_release);
    }
  }

  std::optional<std::uint64_t> Reclaimer::run(std::uint64_t nowMs) {
    if (!m_worker.ready()) {
      return std::nullopt;
    }
    for (const std::string& unit : m_plan.take(nowMs)) {
      m_worker.post<Sampled>(
          [dir = m_targets.at(unit).dir] { return readSample(dir); },
          [this, unit](Sampled out) { onSample(unit, {.end = out.status, .reclaimedBytes = 0}, out.sample); }
      );
    }
    return m_plan.nextDueMs();
  }

  void Reclaimer::forget(const std::string& unit) {
    if (const auto target = m_targets.find(unit); target != m_targets.end()) {
      if (m_plan.forget(unit)) {
        target->second.cancelled->fetch_add(1, std::memory_order_release);
      }
      m_targets.erase(target);
    }
  }

  void Reclaimer::onSample(const std::string& unit, const ReclaimResult& status, const ReclaimSample& sample) {
    const std::uint64_t now = m_clock();
    if (status.end != ReclaimEnd::Done) {
      kLog.debug("reclaim of {}: no memory sample ({})", unit, status.end == ReclaimEnd::Missing ? "gone" : "unreadable");
      m_plan.finished(unit, status, now);
    } else if (const auto bytes = m_plan.sampled(unit, sample, now)) {
      startPass(unit, *bytes);
    }
    m_changed();
  }

  void Reclaimer::startPass(const std::string& unit, std::uint64_t bytes) {
    const auto target = m_targets.find(unit);
    if (target == m_targets.end()) {
      m_plan.finished(unit, {.end = ReclaimEnd::Cancelled, .reclaimedBytes = 0}, m_clock());
      return;
    }
    const auto cancelled = target->second.cancelled;
    m_worker.post<ReclaimResult>(
        [dir = target->second.dir, bytes, cancelled, generation = cancelled->load(std::memory_order_acquire)] {
          return reclaimPass(dir, bytes, cancelled, generation);
        },
        [this, unit, bytes](ReclaimResult result) {
          m_plan.finished(unit, result, m_clock());
          kLog.debug("reclaim of {}: {} of {} MiB asked, {}", unit, result.reclaimedBytes / kMiB, bytes / kMiB,
                     result.end == ReclaimEnd::Done          ? "done"
                         : result.end == ReclaimEnd::NothingCold ? "nothing cold left"
                         : result.end == ReclaimEnd::Cancelled   ? "stopped"
                         : result.end == ReclaimEnd::Missing     ? "scope gone"
                                                                 : "failed");
          m_changed();
        }
    );
  }

} // namespace andromeda::qos
