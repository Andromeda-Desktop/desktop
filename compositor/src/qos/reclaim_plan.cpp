#include "qos/reclaim_plan.h"

#include <algorithm>

namespace andromeda::qos {

  std::uint64_t ReclaimPlan::intervalMs(unsigned level, bool onBattery) const {
    const std::uint64_t base = m_config.baseIntervalMs * (onBattery ? 2 : 1);
    return std::min(base << level, std::max(base, kReclaimMaxIntervalMs));
  }

  ReclaimMode ReclaimPlan::afterPass(const Unit& state, std::uint64_t nowMs) const {
    if (state.frozen) {
      return ReclaimSpent{};
    }
    return ReclaimWaiting{.dueMs = nowMs + intervalMs(state.level, m_onBattery)};
  }

  ReclaimMode ReclaimPlan::afterCancel(const Unit& state) {
    if (state.frozen) {
      return ReclaimSpent{};
    }
    return ReclaimIdle{};
  }

  bool ReclaimPlan::observe(const std::string& unit, const ReclaimInputs& inputs, bool onBattery, std::uint64_t nowMs) {
    m_onBattery = onBattery;
    const bool eligible = reclaimEligible(inputs);
    auto it = m_units.find(unit);
    if (it == m_units.end()) {
      if (!eligible) {
        return false;
      }
      it = m_units.try_emplace(unit, Unit{.mode = ReclaimIdle{}}).first;
    }
    Unit& state = it->second;
    state.frozen = inputs.frozen;
    // A frozen period has one pass, however the scope's tier moves meanwhile; the thaw ends it.
    if (!inputs.frozen && std::holds_alternative<ReclaimSpent>(state.mode)) {
      state.mode = ReclaimIdle{};
    }
    if (eligible) {
      if (std::holds_alternative<ReclaimIdle>(state.mode)) {
        const std::uint64_t waitedUntil = state.lastEndMs ? *state.lastEndMs + intervalMs(state.level, onBattery) : 0;
        state.mode = ReclaimWaiting{.dueMs = std::max(nowMs, waitedUntil)};
      }
      return false;
    }
    if (std::holds_alternative<ReclaimSampling>(state.mode) || std::holds_alternative<ReclaimRunning>(state.mode)) {
      state.mode = ReclaimDraining{.ran = std::holds_alternative<ReclaimRunning>(state.mode)};
      return true;
    }
    if (std::holds_alternative<ReclaimWaiting>(state.mode)) {
      state.mode = ReclaimIdle{};
    } else if (std::holds_alternative<ReclaimGone>(state.mode)) {
      state.mode = afterCancel(state);
    }
    return false;
  }

  std::vector<std::string> ReclaimPlan::take(std::uint64_t nowMs) {
    std::vector<std::string> due;
    for (auto& [unit, state] : m_units) {
      if (const auto* waiting = std::get_if<ReclaimWaiting>(&state.mode); waiting != nullptr && waiting->dueMs <= nowMs) {
        state.mode = ReclaimSampling{};
        due.push_back(unit);
      }
    }
    return due;
  }

  std::optional<std::uint64_t>
  ReclaimPlan::sampled(const std::string& unit, const ReclaimSample& sample, std::uint64_t nowMs) {
    const auto it = m_units.find(unit);
    if (it == m_units.end()) {
      return std::nullopt;
    }
    Unit& state = it->second;
    if (std::holds_alternative<ReclaimForgotten>(state.mode)) {
      m_units.erase(it);
      return std::nullopt;
    }
    if (std::holds_alternative<ReclaimDraining>(state.mode)) {
      state.mode = afterCancel(state);
      return std::nullopt;
    }
    if (!std::holds_alternative<ReclaimSampling>(state.mode)) {
      return std::nullopt;
    }
    // No pass follows a small scope's sample, so it neither weighs refaults nor moves the baseline or the cooldown.
    if (sample.currentBytes < kReclaimSkipBelowBytes) {
      state.mode = afterPass(state, nowMs);
      return std::nullopt;
    }
    // The refaults since the last pass's own pre-pass sample, against the bytes that pass was given; a pass that took
    // nothing says nothing about the app's working set.
    if (state.lastRefaultBytes && state.lastReclaimedBytes > 0) {
      const std::uint64_t refaulted = sample.refaultBytes > *state.lastRefaultBytes ? sample.refaultBytes - *state.lastRefaultBytes : 0;
      if (refaulted > state.lastReclaimedBytes / 10) {
        state.level = std::min(state.level + 1, kReclaimMaxLevel);
      } else if (refaulted <= state.lastReclaimedBytes / 50) {
        state.level = 0;
      }
    }
    state.lastRefaultBytes = sample.refaultBytes;
    state.mode = ReclaimRunning{};
    return std::max(kReclaimMinPassBytes, (sample.currentBytes / 4) >> state.level);
  }

  void ReclaimPlan::finished(const std::string& unit, const ReclaimResult& result, std::uint64_t nowMs) {
    const auto it = m_units.find(unit);
    if (it == m_units.end()) {
      return;
    }
    Unit& state = it->second;
    if (std::holds_alternative<ReclaimForgotten>(state.mode)) {
      m_units.erase(it);
      return;
    }
    // A pass that started always sets the cooldown and the bytes the next comparison uses, whether it ended, was
    // cancelled or lost its cgroup; a sample that no pass followed sets nothing.
    const auto* draining = std::get_if<ReclaimDraining>(&state.mode);
    const bool ran = std::holds_alternative<ReclaimRunning>(state.mode) || (draining != nullptr && draining->ran);
    if (ran) {
      state.lastReclaimedBytes = result.reclaimedBytes;
      state.lastEndMs = nowMs;
    }
    if (draining != nullptr) {
      state.mode = afterCancel(state);
      return;
    }
    if (!ran && !std::holds_alternative<ReclaimSampling>(state.mode)) {
      return;
    }
    switch (result.end) {
    case ReclaimEnd::Missing:
      state.mode = ReclaimGone{};
      break;
    case ReclaimEnd::Cancelled:
      state.mode = afterCancel(state);
      break;
    case ReclaimEnd::Done:
    case ReclaimEnd::NothingCold:
    case ReclaimEnd::Failed:
      state.mode = afterPass(state, nowMs);
      break;
    }
  }

  bool ReclaimPlan::forget(const std::string& unit) {
    const auto it = m_units.find(unit);
    if (it == m_units.end()) {
      return false;
    }
    const ReclaimMode& mode = it->second.mode;
    const bool inFlight = std::holds_alternative<ReclaimSampling>(mode) || std::holds_alternative<ReclaimRunning>(mode);
    if (inFlight || std::holds_alternative<ReclaimDraining>(mode) || std::holds_alternative<ReclaimForgotten>(mode)) {
      it->second = Unit{.mode = ReclaimForgotten{}};
      return inFlight;
    }
    m_units.erase(it);
    return false;
  }

  std::optional<std::uint64_t> ReclaimPlan::nextDueMs() const {
    std::optional<std::uint64_t> next;
    for (const auto& [unit, state] : m_units) {
      if (const auto* waiting = std::get_if<ReclaimWaiting>(&state.mode)) {
        next = std::min(next.value_or(waiting->dueMs), waiting->dueMs);
      }
    }
    return next;
  }

  std::optional<ReclaimView> ReclaimPlan::view(const std::string& unit) const {
    const auto it = m_units.find(unit);
    if (it == m_units.end()) {
      return std::nullopt;
    }
    return ReclaimView{.mode = it->second.mode, .level = it->second.level};
  }

} // namespace andromeda::qos
