#pragma once

#include "render/core/renderer.h"
#include "ui/controls/label.h"
#include "ui/style.h"

// The name under a desktop icon: two lines at most, never higher than the room its cell keeps for it.
namespace desktop_icon_name {

  // Height of two lines of the interface font at the text size in use, px.
  [[nodiscard]] inline float twoLineHeight(Renderer& renderer, float scale) {
    const TextMetrics lines =
        renderer.measureText("Ag\nAg", Style::fontSizeCaption * scale, {.weight = FontWeight::Medium}, 0.0F, 2);
    return lines.bottom - lines.top;
  }

  // The least the second line may take of its own height; tighter, the marks of the two lines touch.
  inline constexpr float kTightestLine = 0.75F;

  // Measures `name` within `room` px. A script from a fallback font can have higher lines than the interface font: the
  // second line of a Nepali name moves up a little, and a name that would need more than that (Thai) gets one line.
  inline void fit(Label& name, Renderer& renderer, float room) {
    name.measure(renderer);
    if (name.height() <= room) {
      return;
    }
    // Line spacing leaves the first line's height as it is.
    if (const float spacing = 2.0F * room / name.height() - 1.0F; spacing >= kTightestLine) {
      name.setLineSpacing(spacing);
      name.measure(renderer);
    }
    if (name.height() > room) {
      name.setLineSpacing(0.0F);
      name.setMaxLines(1);
      name.measure(renderer);
    }
  }

} // namespace desktop_icon_name
