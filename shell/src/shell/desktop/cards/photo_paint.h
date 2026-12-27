#pragma once

#include "shell/desktop/cards/card_paint.h"
#include "shell/desktop/cards/photo_card_model.h"
#include "shell/desktop/widget_grid.h"

#include <string>

namespace desktop_cards {

  struct PhotoPaint {
    std::string path;
    PhotoShape shape = PhotoRounded{};
    PhotoCrop crop;
    float radiusScale = 1.0F;
  };

  // Decodes the photo at drawn size with shared decoder limits and EXIF orientation,
  // clips to the single mask path, and applies the mockup's `kind:'art'` bevel and rim.
  // Returns an empty Raster if the file is missing, unreadable, corrupt, or exceeds limits.
  [[nodiscard]] Raster paintPhoto(const PhotoPaint& paint, desktop_widgets::WidgetSize size, float pixelsPerUnit);

  // Draws the empty Photo card's dashed rounded frame.
  [[nodiscard]] Raster paintPhotoDashedFrame(desktop_widgets::WidgetSize size, float pixelsPerUnit);

  // A white dashed rounded rect, `inset` in from a width x height box.
  struct DashedFrame {
    float width = 0.0F;
    float height = 0.0F;
    float inset = 0.0F;
    float radius = 0.0F;
    float stroke = 0.0F;
    float alpha = 1.0F;
  };
  [[nodiscard]] Raster paintDashedFrame(const DashedFrame& frame, float pixelsPerUnit);

} // namespace desktop_cards
