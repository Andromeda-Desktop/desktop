#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>

extern "C" {
#include <wlr/util/box.h>
}

namespace andromeda {

  // How far the focused window goes up so the on-screen keyboard's case leaves its text cursor free; negative: down.
  // Times are milliseconds of one monotonic clock.
  class KeyboardLiftRule {
  public:
    // Between the cursor rectangle of a lifted window and the case.
    static constexpr int kGap = 24;
    // A move from one field to the next has no field in between.
    static constexpr std::uint64_t kFieldGapMs = 150;

    // `caret` and `area` in one coordinate space, the caret without the lift. A caret the case does not cover, sideways
    // or up and down with the gap, needs none. `screen` is where the cursor can be seen: with no place for it above the
    // case the window goes down.
    [[nodiscard]] static int needed(const wlr_box& caret, const wlr_box& area, const wlr_box& screen = {}) {
      if (area.width <= 0 || area.height <= 0) {
        return 0;
      }
      // A cursor rectangle is often zero wide.
      const bool sideways = caret.x < area.x + area.width && caret.x + std::max(caret.width, 1) > area.x;
      const int bottom = caret.y + caret.height + kGap;
      if (!sideways || bottom <= area.y || caret.y >= area.y + area.height) {
        return 0;
      }
      const int up = std::min(bottom - area.y, area.height);
      const int down = area.y + area.height + kGap - caret.y;
      const bool fitsAbove = screen.height <= 0 || caret.y - up >= screen.y;
      return fitsAbove || caret.y + caret.height + down > screen.y + screen.height ? up : -down;
    }

    // `window` only tells windows apart; no caret when no field reports one.
    [[nodiscard]] int lift(
        const void* window, const std::optional<wlr_box>& caret, const wlr_box& area, std::uint64_t now,
        const wlr_box& screen = {}
    ) {
      if (window != m_window) {
        reset();
        m_window = window;
      }
      if (caret) {
        m_gone.reset();
        m_lift = needed(*caret, area, screen);
      } else if (m_lift != 0) {
        if (!m_gone) {
          m_gone = now;
        } else if (now - *m_gone >= kFieldGapMs) {
          m_gone.reset();
          m_lift = 0;
        }
      }
      return m_lift;
    }

    void reset() {
      m_window = nullptr;
      m_lift = 0;
      m_gone.reset();
    }

    // When lift() has to be asked again though nothing else changed.
    [[nodiscard]] std::optional<std::uint64_t> wake() const {
      return m_gone ? std::optional(*m_gone + kFieldGapMs) : std::nullopt;
    }

  private:
    const void* m_window = nullptr;
    int m_lift = 0;
    std::optional<std::uint64_t> m_gone; // when the field went
  };

} // namespace andromeda
