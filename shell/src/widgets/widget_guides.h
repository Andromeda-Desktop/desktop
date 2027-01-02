#pragma once

#include "widgets/widget_grid.h"

#include <optional>
#include <span>

// The lines that what is moved or sized in an editor is drawn to. They help and never hold: past their reach the box
// goes where the pointer takes it.
namespace desktop_widgets {

  // In logical px before the UI scale, for every editor of widgets.
  // How near a line has to be to draw what is dragged to it.
  inline constexpr float kGuideReach = 6.0F;
  inline constexpr float kGuideMargin = 24.0F;
  // What an arrow key moves or sizes by, and with Shift.
  inline constexpr float kArrowStep = 8.0F;
  inline constexpr float kFarStep = 40.0F;

  struct GuideField {
    // The screen, and the margin that its edges keep.
    float width = 0.0F;
    float height = 0.0F;
    float margin = 0.0F;
    // How near an edge or a middle has to come.
    float reach = 0.0F;
    // The other boxes on the screen.
    std::span<const WidgetBox> others;
  };

  struct Guided {
    WidgetBox box;
    // The upright line at this x, and the level one at this y, that the box lies on.
    std::optional<float> x = std::nullopt;
    std::optional<float> y = std::nullopt;
  };

  // Moves `box` so that its nearest edge or middle lies on a line.
  [[nodiscard]] Guided guideMove(const WidgetBox& box, const GuideField& field);
  // The same for the bottom right corner of a box whose top left stays.
  [[nodiscard]] Guided guideSize(const WidgetBox& box, const GuideField& field);

} // namespace desktop_widgets
