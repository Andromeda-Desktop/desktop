#pragma once

#include "ui/controls/flex.h"

#include <functional>
#include <memory>
#include <string>

class Node;

// A page's rows standing together: a quiet name, then rows (name first, control at the end) on one fill with
// hairlines between them.
namespace settings::group {

  // The name and the empty card, under `content`; `trailing` stands at the end of the name's line. Returns the card.
  Flex& add(Flex& content, std::string title, float scale, std::unique_ptr<Node> trailing = nullptr);
  // A group's card without a name line.
  [[nodiscard]] std::unique_ptr<Flex> card(float scale);
  // "More >" for the name's line; `name` is what a screen reader calls it.
  [[nodiscard]] std::unique_ptr<Node>
  more(std::string text, std::string name, float scale, std::function<void()> open);
  // A row of a card; with a subtitle it wraps under the name.
  [[nodiscard]] std::unique_ptr<Flex>
  row(std::string title, std::unique_ptr<Node> control, float scale, std::string subtitle = {});
  // A value and the arrow that opens the rest; the whole row presses it.
  [[nodiscard]] std::unique_ptr<Flex>
  link(std::string title, std::string value, float scale, std::function<void()> open);
  // Puts the hairlines between the rows of a filled card.
  void rule(Flex& card, float scale);

} // namespace settings::group
