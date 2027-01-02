#pragma once

#include "widgets/widget_grid.h"

#include <cstdint>

class Node;
class Renderer;

namespace desktop_edit {

  enum class CornerButton : std::uint8_t { Remove, Resize };

  // Draws the round button that stands on a widget's corner in both editors, at `rect` of `parent`.
  void drawCornerButton(
      Node& parent, Renderer& renderer, CornerButton button, const desktop_widgets::WidgetBox& rect, float scale,
      bool hovered
  );

} // namespace desktop_edit
