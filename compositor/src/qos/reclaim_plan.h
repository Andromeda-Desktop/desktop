#pragma once

#include "qos/policy.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// When and how much memory the QoS actuator reclaims from an app scope that stays hidden (docs/qos.md §5). Pure: no
// I/O, no clock; the caller passes the time and the numbers it read, and does the reclaim itself.
namespace andromeda::qos {

  inline constexpr std::uint64_t kReclaimBaseIntervalMs = 5ULL * 60 * 1000;
  inline constexpr std::uint64_t kReclaimMaxIntervalMs = 60ULL * 60 * 1000;
  inline constexpr std::uint64_t kReclaimMinPassBytes = 16ULL << 20;
  inline constexpr std::uint64_t kReclaimSkipBelowBytes = 64ULL << 20; // a scope this small is not worth a pass
  // Doublings of the interval (and halvings of the pass) after refaults; the interval cap is reached by then.
  inline constexpr unsigned kReclaimMaxLevel = 4;

  // What the controller knows of a scope at one evaluation. `hidden`: no window of the app is shown. `tier` is the
  // policy's own decision, not the one a hold raised (a hot laptop's thermal hold must not page out a running app);
  // `frozen` is the final one, so any freeze counts (policy, window rule, a memory.relief hold on mains, app.freeze).
  // `thawIntent`: the user is reaching for the app (switcher, overview).
  struct ReclaimInputs {
    Tier tier = Tier::Focus;
    bool hidden = false;
    bool frozen = false;
    bool thawIntent = false;
  };

  // A scope is reclaimed only while it is hidden for good (Tier::HiddenLong) or frozen, and never while the user
  // reaches for it. Hidden and unfrozen below HiddenLong is not yet (a brief switch must not page an app out).
  [[nodiscard]] constexpr bool reclaimEligible(const ReclaimInputs& inputs) {
    return inputs.hidden && !inputs.thawIntent && (inputs.tier == Tier::HiddenLong || inputs.frozen);
  }

  struct ReclaimConfig {
    std::uint64_t baseIntervalMs = kReclaimBaseIntervalMs; // doubled on battery
  };

  // What the actuator read from the scope's cgroup before a pass.
  struct ReclaimSample {
    std::uint64_t currentBytes = 0;
    std::uint64_t refaultBytes = 0; // workingset_refault_anon + workingset_refault_file, in bytes: only grows
  };

  enum class ReclaimEnd : std::uint8_t {
    Done,        // every requested byte was asked for
    NothingCold, // a chunk returned EAGAIN: the kernel found no more cold pages
    Missing,     // the cgroup or its memory.reclaim is gone (ENOENT)
    Failed,      // any other error
    Cancelled,   // the generation check stopped it
  };

  struct ReclaimResult {
    ReclaimEnd end = ReclaimEnd::Done;
    std::uint64_t reclaimedBytes = 0; // the sum of the chunk sizes the kernel accepted: a running app refills memory.current meanwhile
  };

  // The state of one scope's reclaim, one mode at a time.
  struct ReclaimIdle {};                                // not eligible, or just left
  struct ReclaimWaiting { std::uint64_t dueMs = 0; };   // eligible; the next pass starts at dueMs
  struct ReclaimSampling {};                            // the memory sample is being read
  struct ReclaimRunning {};                             // a pass is writing memory.reclaim
  struct ReclaimSpent {};                               // frozen after its pass: a frozen cgroup cannot fault, so no more passes until it thaws
  struct ReclaimGone {};                                // ENOENT: no more tries until it leaves and comes back
  struct ReclaimDraining { bool ran = false; };         // left eligibility with a job out; `ran`: a pass had started, so it still sets the cooldown
  struct ReclaimForgotten {};                           // the scope is gone with a job out: its result drops the entry
  using ReclaimMode = std::variant<
      ReclaimIdle, ReclaimWaiting, ReclaimSampling, ReclaimRunning, ReclaimSpent, ReclaimGone, ReclaimDraining,
      ReclaimForgotten>;

  struct ReclaimView {
    ReclaimMode mode;
    unsigned level = 0;
  };

  // One job per scope is out at a time (a sample or a pass), so the worker runs them in order without overlap.
  class ReclaimPlan {
  public:
    explicit ReclaimPlan(ReclaimConfig config = {}) : m_config(config) {}

    // The scope's state at `nowMs`, each evaluation. A scope that is not eligible loses its due time and cancels a job
    // in flight; the return value is true then, and the worker must stop at its next check. A scope that stays frozen
    // gets one pass; the next one waits for it to thaw (and then the refaults of the thawed time count).
    bool observe(const std::string& unit, const ReclaimInputs& inputs, bool onBattery, std::uint64_t nowMs);
    // The scopes whose pass is due: each starts by reading a sample, so it is out from now on.
    [[nodiscard]] std::vector<std::string> take(std::uint64_t nowMs);
    // The sample of a scope returned by take. Returns the bytes to ask the kernel for, or nullopt when there is no
    // pass (the scope is small, or it was cancelled). Before each pass the refaults since the last one are weighed
    // against the bytes that pass reclaimed: over 10 % the interval doubles and the pass halves, at most 2 % both
    // return to the base.
    [[nodiscard]] std::optional<std::uint64_t> sampled(const std::string& unit, const ReclaimSample& sample, std::uint64_t nowMs);
    // The end of a pass, or of a sample that could not be read (then `reclaimedBytes` is 0).
    void finished(const std::string& unit, const ReclaimResult& result, std::uint64_t nowMs);
    // The scope is gone. True when a job is in flight and must be cancelled.
    bool forget(const std::string& unit);

    // The earliest due time of any waiting scope.
    [[nodiscard]] std::optional<std::uint64_t> nextDueMs() const;
    [[nodiscard]] std::optional<ReclaimView> view(const std::string& unit) const;
    [[nodiscard]] std::uint64_t intervalMs(unsigned level, bool onBattery) const;

  private:
    struct Unit {
      ReclaimMode mode{};
      bool frozen = false; // as of the last observe
      unsigned level = 0;
      std::optional<std::uint64_t> lastRefaultBytes{}; // read before the last pass
      std::uint64_t lastReclaimedBytes = 0;            // what that pass reclaimed
      std::optional<std::uint64_t> lastEndMs{};        // the last pass or sample ended; a re-entry waits out the interval
    };

    // The mode after a pass or a skipped sample ended: Spent while frozen, else the next periodic pass.
    [[nodiscard]] ReclaimMode afterPass(const Unit& state, std::uint64_t nowMs) const;
    // A pass stopped by a state change: Spent while still frozen (the frozen period had its pass), else Idle.
    [[nodiscard]] static ReclaimMode afterCancel(const Unit& state);

    ReclaimConfig m_config;
    bool m_onBattery = false;
    std::map<std::string, Unit> m_units;
  };

} // namespace andromeda::qos
