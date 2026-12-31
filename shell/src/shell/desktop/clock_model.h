#pragma once

#include "config/schema/widget_schema.h"
#include "config/widget_setting_value.h"
#include "design_tokens.h"
#include "shell/auth/clock_view.h"
#include "tokens/desktop_clock.h"

#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

// What the desktop clock shows, from its saved settings and the time.
namespace desktop_clock {

  using SettingsMap = std::unordered_map<std::string, WidgetSettingValue>;

  enum class Material : std::uint8_t { Glass, Solid, Tint };

  // One of the faces of the desktop clock. Thickness and width are the font's wght and wdth axes.
  // The thinnest stroke of a face's digits at one weight, as a share of their height (measured on the font).
  struct StrokeShare {
    int weight = 0;
    float share = 0.0F;
  };

  struct Face {
    std::string_view id;
    // Under assets/fonts/lock.
    std::string_view file;
    std::string_view family;
    int weight = 300;
    int weightMin = 100;
    int weightMax = 900;
    // widthMax 0: the font has no width axis.
    int width = 0;
    int widthMin = 0;
    int widthMax = 0;
    // Further axes ("ROND=100").
    std::string_view axes;
    bool devanagari = false;
    // By weight, lightest first.
    std::span<const StrokeShare> strokes;
  };

  // Light first: the default.
  [[nodiscard]] std::span<const Face> faces() noexcept;
  [[nodiscard]] const Face& faceById(std::string_view id) noexcept;

  struct Settings {
    std::string face = "light";
    // 0: the face's own.
    int weight = 0;
    int width = 0;
    // The height of the digits in logical px at ui scale 1.
    float size = Tokens::componentDesktopClockSize;
    Material material = Material::Glass;
    // Its glass from 0, clear, to 100, frosted.
    int frost = 0;
    // "#rrggbb"; empty: the ink that reads on the wallpaper.
    std::string colour;
    bool stacked = false;
    // Behind what stands in front in the wallpaper.
    bool behind = true;
    bool date = true;
    // The own time format of a digital clock saved before; empty: the desktop's 12 or 24 hours.
    std::string format;
    std::string timezone;

    bool operator==(const Settings&) const = default;
  };

  // The saved keys settingsFrom reads that the old editor's controls do not have, for config validation.
  [[nodiscard]] andromeda::config::schema::WidgetSettingSchema settingSchema();
  [[nodiscard]] Settings settingsFrom(const SettingsMap& settings);
  // False for a saved clock of a style the glass clock does not draw (analog, word grid).
  [[nodiscard]] bool drawsClock(const SettingsMap& settings) noexcept;
  // The size a clock saved without one takes from its old box; no box: the old clock's natural size.
  [[nodiscard]] float sizeFromBox(float width, float height, float uiScale) noexcept;

  // The thinnest stroke of the digits as these settings draw them, as a share of their height.
  [[nodiscard]] float thinnestStroke(const Settings& settings) noexcept;
  // How far the strokes of digits `height` px high are drawn outward so that none is thinner than 5 px; the saved
  // weight stays as it is.
  [[nodiscard]] float strokeGrow(const Settings& settings, float height) noexcept;

  // What the clock shows at `now`. `glass`: the digits are wanted as glass, where the settings ask for it.
  [[nodiscard]] ClockState
  stateAt(const Settings& settings, std::chrono::system_clock::time_point now, bool hour24, bool glass);

  // The time and the date at `now`, the date also where the clock hides it: the clock's name for a screen reader.
  [[nodiscard]] std::string
  spokenText(const Settings& settings, std::chrono::system_clock::time_point now, bool hour24);

  [[nodiscard]] std::chrono::milliseconds untilNextMinute(std::chrono::system_clock::time_point now);

} // namespace desktop_clock
