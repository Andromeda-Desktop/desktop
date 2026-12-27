#pragma once

#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/palette.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

class Node;

// A page's rows standing together: a quiet name, then rows (name first, control at the end) on one fill with
// hairlines between them.
namespace settings::group {

  // The line that names a group, the one look of a section heading; `trailing` at its end.
  [[nodiscard]] std::unique_ptr<Flex> name(std::string title, float scale, std::unique_ptr<Node> trailing = nullptr);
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
  // A value and the arrow that opens the rest; the whole row presses it. `glyph` leads the row.
  [[nodiscard]] std::unique_ptr<Flex>
  link(std::string title, std::string value, float scale, std::function<void()> open, std::string glyph = {});
  // Whether a card holds a row. A filled Flex has its background as a child, so its children are never empty.
  [[nodiscard]] bool hasRows(const Flex& card);
  // Puts the hairlines between the rows of a filled card.
  void rule(Flex& card, float scale);

  [[nodiscard]] std::unique_ptr<Node> button(
      std::string text, ButtonVariant variant, float scale, std::function<void()> press, std::string glyph = {}
  );

  // The thing a page is about: a round symbol, its name, one line of state and its actions.
  struct Feature {
    std::string glyph;
    bool on = true; // the symbol stands on the accent
    std::string title;
    std::string status;
    std::string statusGlyph;
    ColorRole statusRole = ColorRole::Label2;
    std::vector<std::unique_ptr<Node>> actions;
    std::string statusRest; // follows the status in the quiet colour
  };
  // Returns its card, for rows that belong with it.
  Flex& feature(Flex& content, Feature feature, float scale);

} // namespace settings::group
