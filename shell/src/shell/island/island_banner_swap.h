#pragma once

#include "design_tokens.h"
#include "shell/motion_presence.h"

#include <cstdint>

// Whose text the banner card draws. When another banner takes the card, the drawn text leaves first, then the card is
// filled with the newest banner and that text arrives (rulebook 7.4 Cross the faces). Ids are notification ids; 0: none.
class IslandBannerSwap {
public:
  struct Step {
    bool fill = false;  // lay the shown banner's text out now
    bool start = false; // run travel() from 0 to 1 again
  };

  // The island shows banner `id`. `seen`: the card is on screen and motion is on, so its text may not jump.
  Step show(std::uint32_t id, bool seen) noexcept {
    if (m_drawn == 0 || !seen) {
      m_drawn = id;
      m_phase = Phase::Still;
      m_text = MotionPresence(1.0F);
      return {.fill = true};
    }
    if (id == m_drawn) {
      if (m_phase != Phase::Leaving) {
        return {.fill = true};
      }
      m_phase = Phase::Arriving;
      m_text.begin();
      return {.fill = true, .start = true};
    }
    if (m_phase == Phase::Leaving) {
      return {};
    }
    m_phase = Phase::Leaving;
    m_text.begin();
    return {.start = true};
  }

  // `t` of the travel; `current` is the banner the island shows, 0 for none. True when the card must be filled with it.
  bool travel(float t, std::uint32_t current) noexcept {
    if (m_phase == Phase::Arriving) {
      m_text.enter(t, Tokens::motionFaceGate);
      return false;
    }
    if (m_phase != Phase::Leaving) {
      return false;
    }
    m_text.leave(t);
    if (t < Tokens::motionFaceGate || current == 0) {
      return false;
    }
    m_drawn = current;
    m_phase = Phase::Arriving;
    m_text.begin();
    return true;
  }

  // The travel ended. With no banner to arrive the card stays empty and takes the next one at once.
  void done() noexcept {
    if (m_phase == Phase::Leaving) {
      m_drawn = 0;
    } else {
      m_text = MotionPresence(1.0F);
    }
    m_phase = Phase::Still;
  }

  // The card left the screen or was built anew: the next banner shows at once.
  void forget() noexcept { *this = IslandBannerSwap(); }

  // The banner a press on the card means.
  [[nodiscard]] std::uint32_t drawn() const noexcept { return m_drawn; }
  [[nodiscard]] float text() const noexcept { return m_text.value(); }

private:
  enum class Phase : std::uint8_t { Still, Leaving, Arriving };

  std::uint32_t m_drawn = 0;
  Phase m_phase = Phase::Still;
  MotionPresence m_text{1.0F};
};
