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

// What the desktop clock shows, from its saved settings and the time. The user's own text is drawn as a clock is, with
// its words in place of the time.
namespace desktop_clock {

  using SettingsMap = std::unordered_map<std::string, WidgetSettingValue>;

  // The widget types.
  inline constexpr std::string_view kClockType = "clock";
  inline constexpr std::string_view kWordsType = "words";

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

  // The fonts for the user's own words; those with `devanagari` write Nepali too.
  [[nodiscard]] std::span<const Face> wordFaces() noexcept;
  [[nodiscard]] bool hasDevanagari(std::string_view text) noexcept;
  // Whether `face` is one of the fonts to offer for `text`.
  [[nodiscard]] bool writes(const Face& face, std::string_view text) noexcept;
  // The font of `id`, or the first one that writes `text` where that one cannot.
  [[nodiscard]] const Face& wordFace(std::string_view id, std::string_view text) noexcept;

  inline constexpr int kSpacingMin = -8;
  inline constexpr int kSpacingMax = 40;
  inline constexpr int kTiltMax = 20;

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
    // The user's own words in place of the time, a line each; the size is then the height of a capital letter.
    bool words = false;
    std::string text;
    // Between the letters, in hundredths of their size.
    int spacing = 0;
    // Degrees, up to the right.
    int tilt = 0;

    bool operator==(const Settings&) const = default;
  };

  // The saved keys settingsFrom reads that the old editor's controls do not have, for config validation.
  [[nodiscard]] andromeda::config::schema::WidgetSettingSchema settingSchema();
  [[nodiscard]] andromeda::config::schema::WidgetSettingSchema wordSchema();
  // The saved and drawn text, capped at a whole grapheme within the byte limit.
  [[nodiscard]] std::string wordText(std::string_view text);
  [[nodiscard]] Settings settingsFrom(const SettingsMap& settings);
  // For a widget of `type`, one that drawn() is true for.
  [[nodiscard]] Settings settingsFrom(std::string_view type, const SettingsMap& settings);
  // Whether a widget is a clock or a text that DesktopGlassClock draws.
  [[nodiscard]] bool drawn(std::string_view type, const SettingsMap& settings) noexcept;
  // The font these settings draw with.
  [[nodiscard]] const Face& faceOf(const Settings& settings) noexcept;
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
