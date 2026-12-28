#pragma once

#include <string>

namespace desktop_cards {

  // What a card with nothing to show says instead: a symbol, a title, one line and at most one button.
  struct CardNotice {
    std::string symbol;
    std::string title;
    std::string line;
    std::string button;

    bool operator==(const CardNotice&) const = default;
  };

} // namespace desktop_cards
