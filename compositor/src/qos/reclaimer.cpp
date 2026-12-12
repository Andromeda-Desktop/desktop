#include "qos/reclaimer.h"

#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "qos/file_text.h"

#include <algorithm>
#include <charconv>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace andromeda::qos {

  namespace {

    constexpr Logger kLog("qos");
    constexpr std::uint64_t kChunkBytes = 64ULL << 20; // a focus change stops a pass within one chunk
    constexpr std::uint64_t kMiB = 1ULL << 20;

    struct Sampled {
      bool valid = false;
      ReclaimSample sample;
    };

    // A removed cgroup answers the write with ENOENT (open) or ENODEV (an open file); the write retries EINTR itself.
    ReclaimEnd endOf(const std::error_code& error) {
      if (error == std::errc::no_such_file_or_directory || error == std::errc::no_such_device) {
        return ReclaimEnd::Missing;
      }
      return error == std::errc::resource_unavailable_try_again ? ReclaimEnd::NothingCold : ReclaimEnd::Failed;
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

    // memory.current in bytes; nullopt when the file cannot be read (a gone cgroup shows on the write instead).
    std::optional<std::uint64_t> memoryCurrent(const std::string& dir) {
      const std::string text = readFile(dir + "/memory.current");
      return number(std::string_view(text).substr(0, text.find('\n')));
    }

    Sampled readSample(const std::string& dir) {
      Sampled out;
      const std::optional<std::uint64_t> current = memoryCurrent(dir);
      const std::string stat = readFile(dir + "/memory.stat");
      if (!current || stat.empty()) {
        return out;
      }
      // The kernel counts pages.
      const auto pageBytes = static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE));
      out.valid = true;
      out.sample.currentBytes = *current;
      out.sample.refaultBytes = (statValue(stat, "workingset_refault_anon") + statValue(stat, "workingset_refault_file")) * pageBytes;
      return out;
    }

    ReclaimResult reclaimPass(
        const std::string& dir, std::uint64_t bytes, const std::shared_ptr<std::atomic<std::uint64_t>>& cancelled,
        std::uint64_t generation
    ) {
      const std::optional<std::uint64_t> before = memoryCurrent(dir);
      ReclaimEnd end = ReclaimEnd::Done;
      for (std::uint64_t left = bytes; left > 0;) {
        if (cancelled->load(std::memory_order_acquire) != generation) {
          end = ReclaimEnd::Cancelled;
          break;
        }
        const std::uint64_t chunk = std::min(left, kChunkBytes);
        if (const std::error_code written = writeKernelAttribute(dir + "/memory.reclaim", std::to_string(chunk))) {
          end = endOf(written);
          break;
        }
        left -= chunk;
      }
      const std::optional<std::uint64_t> after = memoryCurrent(dir);
      return {.end = end, .reclaimedBytes = before && after && *before > *after ? *before - *after : 0};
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
          [this, unit](Sampled out) { onSample(unit, out.valid, out.sample); }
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

  void Reclaimer::onSample(const std::string& unit, bool valid, const ReclaimSample& sample) {
    const std::uint64_t now = m_clock();
    if (!valid) {
      kLog.debug("reclaim of {}: memory files unreadable", unit);
      m_plan.finished(unit, {.end = ReclaimEnd::Failed, .reclaimedBytes = 0}, now);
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
