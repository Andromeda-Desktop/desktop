#pragma once

#include <cstdint>
#include <span>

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
