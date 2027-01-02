#pragma once

#include "widgets/widget_grid.h"

namespace desktop_edit {

  struct EditMetrics {
    float close = 0.0F;
    float closeRoundInset = 0.0F;
    float ringGap = 0.0F;
    float panelGap = 0.0F;
    float panelHeight = 0.0F;
    float buttonHeight = 0.0F;
    float segment = 0.0F;
    float edge = 0.0F;
    float searchWidth = 0.0F;
    float chipGap = 0.0F;
    float previewHeight = 0.0F;
    float previewGap = 0.0F;
    float captionGap = 0.0F;
    float captionHeight = 0.0F;
    float styleWidth = 0.0F;

    // The tokens at a ui scale.
    [[nodiscard]] static EditMetrics at(float scale);
  };

  // Where the buttons of a widget lie, on a screen of this size: the one that removes it on its leading corner, the one
  // that sizes it at the bottom right. A round widget has no corners, so they move in to its rim.
  struct CornerRects {
    desktop_widgets::WidgetBox remove;
    desktop_widgets::WidgetBox resize;
  };
  [[nodiscard]] CornerRects cornerRects(
      const desktop_widgets::WidgetBox& widget, float radius, float screenWidth, float screenHeight, bool rtl,
      const EditMetrics& metrics
  );

} // namespace desktop_edit
