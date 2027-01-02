#pragma once

#include "ui/controls/button.h"

#include <functional>
#include <memory>

class Flex;
class Node;
class Renderer;

// What the bars that float over the pages are made of.
namespace viewer {

  struct HighlightColor;

  // A window narrower than this has less in the line at the foot of Office mode.
  inline constexpr float kFootNarrow = 620.0F;
  // With less than this beside the sidebar Redo leaves the title line of Office mode.
  inline constexpr float kRedoFrom = 480.0F;

  [[nodiscard]] std::unique_ptr<Flex> barCapsule(float scale);
  [[nodiscard]] std::unique_ptr<Node> barDivider(float scale);
  // The capsule with its shadow, laid out at its own size.
  [[nodiscard]] std::unique_ptr<Node> floatingBar(Renderer& renderer, std::unique_ptr<Flex> card, float scale);
  // Of a tool in a bar that has many: what is on is tinted, not filled, as Save beside them is the one to press.
  [[nodiscard]] Button::ButtonPalette litPalette();
  // A colour to press; `ring` gets what shows that it is the one in hand.
  [[nodiscard]] std::unique_ptr<Node> colorDot(const HighlightColor& color, Node** ring, float scale, std::function<void()> run);

} // namespace viewer
