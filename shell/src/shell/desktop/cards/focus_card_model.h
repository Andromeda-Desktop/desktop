#pragma once

#include "notification/focus_timer.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace desktop_cards {

  inline constexpr int kFocusTicks = 60;
  // Where the ticks and the glow stand, in the card's units.
  inline constexpr float kFocusCentre = 80.0F;
  inline constexpr float kFocusGlowRing = 66.0F;
  inline constexpr float kFocusGlowRadius = 84.0F;

  enum class FocusPhase : std::uint8_t { Idle, Running, Paused };

  struct FocusCardData {
    FocusPhase phase = FocusPhase::Idle;
    // "18:24", or "1:05:00".
    std::string time;
    bool hours = false;
    // How many ticks from 12 o'clock are lit, the last one amber; none while idle.
    int lit = 0;

    bool operator==(const FocusCardData&) const = default;
  };

  // The widget's `minutes`, held within what the timer takes.
  [[nodiscard]] std::chrono::seconds focusLength(std::int64_t minutes);

  // `length` is this widget's: an idle card shows it, a run keeps the one it started with.
  [[nodiscard]] FocusCardData
  focusCard(const focus_timer::State& state, std::chrono::seconds length, focus_timer::TimePoint now);

  // Until the shown second changes; empty unless running.
  [[nodiscard]] std::optional<std::chrono::milliseconds>
  focusNextChange(const focus_timer::State& state, focus_timer::TimePoint now);

  // What a press on the card does.
  [[nodiscard]] focus_timer::Event focusPress(const focus_timer::State& state, std::chrono::seconds length);

  // The amber glow's opacity `distance` units from its centre.
  [[nodiscard]] float focusGlowAlpha(float distance);
  // The strongest the glow gets under a box of the card, wherever the lit tick stands.
  [[nodiscard]] float focusGlowUnder(float x, float y, float width, float height);

} // namespace desktop_cards
