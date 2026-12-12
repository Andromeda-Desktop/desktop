#pragma once

#include "core/main_loop_worker.h"
#include "qos/reclaim_plan.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>

struct wl_event_loop;

namespace andromeda::qos {

  // Reclaims the cold memory of app scopes that stay hidden (docs/qos.md §5): ReclaimPlan decides, this class reads
  // the cgroup and writes memory.reclaim on its own worker thread, so a reclaim never blocks the compositor.
  class Reclaimer {
  public:
    // `changed` runs on the loop after a job ended: the plan's next due time moved, so the owner arms its timer
    // again. `clock` gives the milliseconds the owner passes to observe() and run().
    Reclaimer(wl_event_loop* loop, std::function<void()> changed, std::uint64_t (*clock)(), ReclaimConfig config = {});
    // Cancels the passes in flight; the worker ends them at the next chunk.
    ~Reclaimer();
    Reclaimer(const Reclaimer&) = delete;
    Reclaimer& operator=(const Reclaimer&) = delete;

    // The scope's tier and frozen state, each evaluation. A scope that leaves the reclaimed tiers stops a pass within
    // one chunk.
    void observe(const std::string& unit, const std::string& cgroupDir, Tier tier, bool frozen, bool onBattery, std::uint64_t nowMs);
    // Starts the passes that are due. Returns when the next one is due, or nullopt while no scope waits.
    std::optional<std::uint64_t> run(std::uint64_t nowMs);
    // The scope is gone.
    void forget(const std::string& unit);

  private:
    struct Target {
      std::string dir;
      // Counts cancellations; a pass compares it with the value it started with between its chunks.
      std::shared_ptr<std::atomic<std::uint64_t>> cancelled = std::make_shared<std::atomic<std::uint64_t>>(0);
    };
    void onSample(const std::string& unit, const ReclaimResult& status, const ReclaimSample& sample);
    void startPass(const std::string& unit, std::uint64_t bytes);

    ReclaimPlan m_plan;
    std::map<std::string, Target> m_targets;
    std::function<void()> m_changed;
    std::uint64_t (*m_clock)();
    // Last member: joined first, before the targets its jobs use are gone.
    MainLoopWorker m_worker;
  };

} // namespace andromeda::qos
