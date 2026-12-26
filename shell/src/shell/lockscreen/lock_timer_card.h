#pragma once

#include "countdown/countdown.h"
#include "shell/auth/auth_layout.h"
#include "shell/lockscreen/lock_timers.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

class CountdownRingNode;
class Glyph;
class Label;
class Node;
class RectNode;
class Renderer;

// Rulebook 9.15 timer on the lock screen, 32 above the account. Counting: a small card with a ring, the time left and
// the timer's name. Ended: the call card's shape with "Stop" and "+1 min", which work without a password. The name shows
// only when notification content is shown, else the timer's length stands for it. An alarm that rings has the same card, with
// "Snooze 9 min" as its second answer, and goes before every timer.
class LockTimerCard {
public:
  struct State {
    std::optional<LockAlarm> alarm;
    // Shows without an alarm. Neither = no card.
    std::optional<countdown::Item> timer;
    // Further timers behind this one.
    std::size_t more = 0;
    bool showName = false;
    std::string timeFormat;
  };
  enum class Hit : std::uint8_t { None, Stop, Later };

  void build(Node& parent);
  void setState(State state) { m_state = std::move(state); }
  [[nodiscard]] const State& state() const noexcept { return m_state; }
  [[nodiscard]] bool shown() const noexcept { return m_state.alarm.has_value() || m_state.timer.has_value(); }
  // `bottom` = the y the card ends at (32 above the account column); centred on `cx`.
  void layout(Renderer& renderer, float cx, float bottom, float scale, const countdown::Clock& now);
  [[nodiscard]] Hit hitTest(float x, float y) const;
  // Until the time shown changes; nullopt while nothing counts.
  [[nodiscard]] std::optional<std::chrono::milliseconds> nextChange(const countdown::Clock& now) const;

  // Card height at scale 1 with the 32 gap above the account column (for AuthPlacementInput); 0 = no card.
  [[nodiscard]] float blockHeight() const;

private:
  // It rings, or rang to the end: the card with the answers.
  [[nodiscard]] bool ended() const {
    return m_state.alarm.has_value() || (m_state.timer.has_value() && m_state.timer->state == countdown::State::Done);
  }
  void layoutCounting(Renderer& renderer, float cx, float bottom, float s, const countdown::Clock& now);
  void layoutEnded(Renderer& renderer, float cx, float bottom, float s);

  State m_state;
  Node* m_group = nullptr;
  RectNode* m_bg = nullptr;
  RectNode* m_disc = nullptr; // the ring's track, or the disc behind the bell
  CountdownRingNode* m_ring = nullptr;
  Glyph* m_glyph = nullptr;
  Label* m_title = nullptr;
  Label* m_detail = nullptr;
  RectNode* m_stop = nullptr;
  Label* m_stopLabel = nullptr;
  RectNode* m_later = nullptr; // one more minute, or a snooze
  Label* m_laterLabel = nullptr;
  AuthRect m_stopRect;
  AuthRect m_laterRect;
};
