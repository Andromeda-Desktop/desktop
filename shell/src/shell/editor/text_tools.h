#pragma once

#include "shell/desktop/clock_model.h"
#include "shell/editor/editor_chrome.h"
#include "shell/editor/picture_colours.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

// The Text tab of both sides, and what it shares with the desktop's Clock tab: what its card shows for a widget that
// DesktopGlassClock draws, and what its tools change in that widget's settings.
namespace editor {

  using WidgetSettings = desktop_clock::SettingsMap;

  // The ink of Color accent.
  [[nodiscard]] Color accentInk();

  // The card for `text`. `note`: why nothing stands in front of it.
  [[nodiscard]] ClockTools
  textTools(const desktop_clock::Settings& text, const PictureColours& inks, std::string note);
  // The material, its frost and the colours.
  void fillInk(ClockTools& tools, const desktop_clock::Settings& widget, const PictureColours& inks);

  // A new text: its settings before anything is typed.
  [[nodiscard]] WidgetSettings newText();

  // Index into textTools().fonts.
  void pickTextFont(WidgetSettings& settings, std::size_t index);
  // The width only where the font has one. `type`: the widget's.
  void setShape(std::string_view type, WidgetSettings& settings, float weight, float width);
  void setSlider(WidgetSettings& settings, ClockSlider slider, float value);
  void pickMaterial(WidgetSettings& settings, std::size_t index);
  void pickColour(WidgetSettings& settings, const PictureColours& inks, std::size_t index);
  void setColour(WidgetSettings& settings, const Color& colour);

} // namespace editor
