#pragma once

#include "lockscreen/lockscreen_settings.h"
#include "shell/auth/clock_style.h"
#include "shell/desktop/clock_model.h"
#include "shell/editor/editor_chrome.h"
#include "shell/editor/picture_colours.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The clock as the editor's tools name and show it: the same fonts and looks for the lock screen and the desktop.
namespace editor {

  // Everything of a clock that a look sets, in the lock screen's terms (LockscreenConfig).
  struct ClockLook {
    std::string style = "flex";
    ClockAxisValues axes;
    std::string material = "glass";
    int frost = 0;
    // white | accent | wallpaper | gradient | #rrggbb
    std::string colour = "white";
    // As lockscreen.clock_size.
    std::string size;
    bool operator==(const ClockLook&) const = default;
  };

  // One of the fonts that the card shows first. A width or weight of a font can be one, under a name of its own.
  struct CardFont {
    std::string_view name;
    std::string_view style;
    ClockAxisValues axes;
    // The desktop clock's face for it.
    std::string_view face;
  };
  [[nodiscard]] std::span<const CardFont> lockCardFonts() noexcept;
  // Which of them a clock is; -1: none.
  [[nodiscard]] int cardFontOf(std::string_view style, const ClockAxisValues& axes) noexcept;

  // The time that every sample shows.
  inline constexpr std::string_view kSampleTime = "10:09";
  [[nodiscard]] ClockSample sampleOf(const ClockStyle& style, const ClockAxisValues& axes);
  [[nodiscard]] ClockSample sampleOf(const desktop_clock::Face& face);
  // A font for the user's own `text`, shown with its first word.
  [[nodiscard]] ClockSample sampleOf(const desktop_clock::Face& face, std::string_view text);
  [[nodiscard]] std::string styleName(const ClockStyle& style);

  // A ready-made look; its colour is one of the picture's.
  struct Look {
    std::string_view name;
    ClockLook clock;
    // Into PictureColours.
    std::size_t colour = 0;
  };
  [[nodiscard]] std::span<const Look> looks();
  [[nodiscard]] ClockLook lookFor(const Look& look, const PictureColours& colours);
  // How a look shows in a tile. `inkFrom` and `inkTo`: the wallpaper ink and the end of its gradient.
  [[nodiscard]] LookTile lookTile(std::string name, const ClockLook& look, Color accent, Color inkFrom, Color inkTo);

  [[nodiscard]] ClockLook lookOf(const LockscreenConfig& lock);
  void apply(const ClockLook& look, LockscreenConfig& lock);
  // The desktop's clock and the lock screen's in each other's terms: what the other cannot show comes as near as it can.
  [[nodiscard]] ClockLook lookOf(const desktop_clock::Settings& clock);
  [[nodiscard]] desktop_clock::SettingsMap settingsOf(const ClockLook& look, desktop_clock::SettingsMap settings);

  // A look the user keeps, as text for the config; nullopt for a text that is none.
  [[nodiscard]] std::string keptText(const ClockLook& look);
  [[nodiscard]] std::optional<ClockLook> keptLook(std::string_view text);

  // The ink of lockscreen.clock_color.
  [[nodiscard]] Color inkOf(std::string_view colour, Color accent, Color wallpaper);
  [[nodiscard]] std::string colourText(const Color& colour);

} // namespace editor
