#pragma once

#include <string>

class Shortcut;

// What one quick button shows, from the Quick Settings object it stands for.
namespace desktop_cards {

  struct QuickFace {
    bool toggle = false;
    bool on = false;
    bool available = false;
    std::string glyph;
    std::string label;
    // Why it is not available, when the shortcut can say.
    std::string reason;

    bool operator==(const QuickFace&) const = default;
  };

  [[nodiscard]] QuickFace quickFace(const Shortcut& shortcut);

  // A wheel turn as the shortcut's direction: up is more, down is less, no turn is none.
  [[nodiscard]] int quickScrollDirection(float steps);

} // namespace desktop_cards
