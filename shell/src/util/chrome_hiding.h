#pragma once

#include <cstdint>
#include <span>
#include <utility>

namespace shell {

  // When the bar, one of its islands or the dock leaves the screen edge. Only Never reserves the edge.
  enum class ChromeHiding : std::uint8_t { Never, WhenCovered, Always };

  struct ChromeRect {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
  };

  // What holds one piece on screen or lets it go. `covered` is a window over the piece's resting place.
  struct ChromeHidingFacts {
    bool covered = false;
    bool pointerInside = false;
    // An open panel, menu or popup that belongs to the piece.
    bool held = false;
    bool overview = false;
    // The short look after a workspace change.
    bool peeking = false;
  };

  [[nodiscard]] constexpr bool chromeReservesEdge(ChromeHiding hiding) noexcept {
    return hiding == ChromeHiding::Never;
  }

  [[nodiscard]] constexpr bool chromeShown(ChromeHiding hiding, const ChromeHidingFacts& facts) noexcept {
    const bool wanted = facts.pointerInside || facts.held || facts.overview || facts.peeking;
    switch (hiding) {
    case ChromeHiding::Never:
      return true;
    case ChromeHiding::WhenCovered:
      return wanted || !facts.covered;
    case ChromeHiding::Always:
      return wanted;
    }
    return true;
  }

  // The short look at a bar that hides after a workspace change. It starts a moment after the change, so a run of changes
  // gives one look; until then what is on screen stays, or it would leave, come back for the look and leave again.
  class ChromeLook {
  public:
    void due() noexcept { m_due = true; }
    // Starts the look if a change asked for it.
    [[nodiscard]] bool begin() noexcept {
      if (!m_due) {
        return false;
      }
      start();
      return true;
    }
    void start() noexcept {
      m_due = false;
      m_on = true;
    }
    // Returns true when a look was running.
    bool end() noexcept { return std::exchange(m_on, false); }
    // Whether it keeps a piece that is `shown` now, or brings one that is not.
    [[nodiscard]] bool holds(bool shown) const noexcept { return m_on || (m_due && shown); }

  private:
    bool m_due = false;
    bool m_on = false;
  };

  // The pointer on a bar that shares the dock's edge.
  enum class BarPointer : std::uint8_t { Enter, Move, Press, Leave };

  // Whether the pointer on the bar holds the dock beside it, given whether it did so before. Coming onto the bar anywhere
  // along the dock, it has crossed the dock's place, however few of its steps landed there. It lets go once it moves past
  // the dock's ends or presses the bar, whose panels open where the dock stands.
  [[nodiscard]] constexpr bool
  barPointerHoldsDock(bool held, BarPointer event, float at, float dockStart, float dockExtent) noexcept {
    const bool along = at >= dockStart && at < dockStart + dockExtent;
    return along && (event == BarPointer::Enter || (event == BarPointer::Move && held));
  }

  // Touching edges do not cover, so a window snapped right below the bar leaves it shown.
  [[nodiscard]] constexpr bool chromeOverlaps(const ChromeRect& a, const ChromeRect& b) noexcept {
    return a.width > 0.0F && a.height > 0.0F && b.width > 0.0F && b.height > 0.0F
        && a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
  }

  [[nodiscard]] constexpr bool chromeCovered(const ChromeRect& piece, std::span<const ChromeRect> windows) noexcept {
    for (const ChromeRect& window : windows) {
      if (chromeOverlaps(piece, window)) {
        return true;
      }
    }
    return false;
  }

} // namespace shell
