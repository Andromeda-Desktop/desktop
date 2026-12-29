#pragma once

#include "render/core/color.h"
#include "shell/desktop/cards/battery_card_model.h"
#include "shell/desktop/cards/system_card_model.h"
#include "shell/desktop/cards/weather_card_model.h"
#include "shell/desktop/cards/world_clock_model.h"
#include "widgets/widget_grid.h"

#include <cstdint>
#include <string>
#include <vector>

// The painted parts of the cards, drawn in the mockup's units. Pure CPU work, so it runs on a worker thread.
namespace desktop_cards {

  // The size of a card in the mockup's units, which are logical px at ui scale 1.
  struct CardUnits {
    float width = 0.0F;
    float height = 0.0F;
  };
  [[nodiscard]] CardUnits cardUnits(desktop_widgets::WidgetSize size);

  // A painted ground leaves this much of the card's edge to the glass under it, which draws the edge light.
  inline constexpr float kGroundInset = 1.0F;

  // The inks of card text, which the painted grounds are held for.
  inline constexpr float kInk = 1.0F;
  inline constexpr float kInkSecondary = 0.88F;
  inline constexpr float kInkArtist = 0.82F;
  inline constexpr float kInkDimmed = 0.72F;

  // How wide the lines of a weather card are drawn, in units: nothing painted lies under them. 0 is no line.
  struct WeatherLines {
    float place = 0.0F;
    float temperature = 0.0F;
    float headline = 0.0F;
    float detail = 0.0F;

    bool operator==(const WeatherLines&) const = default;
  };

  // Where the sun of a clear or partly sunny day stands; its disc and halo end 1.6 disc radii from there.
  inline constexpr float kSunDisc = 16.0F;
  inline constexpr float kSunReach = 1.6F * kSunDisc;
  [[nodiscard]] std::pair<float, float> sunCentre(desktop_widgets::WidgetSize size, const WeatherLines& lines);

  // Straight-alpha RGBA.
  struct Raster {
    std::vector<std::uint8_t> rgba;
    int width = 0;
    int height = 0;

    [[nodiscard]] bool empty() const noexcept { return rgba.empty(); }
  };

  // Where each row of the weather curve sits, shared by the painted line and the labels over it.
  inline constexpr float kCurveFirstX = 28.0F;
  inline constexpr float kCurveStepX = 46.6F;
  // The height of point `index` on the curve; empty when the data has no reading there.
  [[nodiscard]] std::optional<float> curveY(const std::vector<WeatherPoint>& points, std::size_t index);

  // The ground of a weather card (the card minus the inset): sky, curve, rules, day icons and range bars.
  [[nodiscard]] Raster paintWeather(
      const WeatherCardData& card, desktop_widgets::WidgetSize size, const WeatherLines& lines, float pixelsPerUnit
  );

  struct MusicPaint {
    // Empty or unreadable: the stand-in cover, and no album colours.
    std::string artPath;
    // Corner radius setting, applied to the cover.
    float radiusScale = 1.0F;
    // The large card keeps a row for the next track; without one its cover and record take the room.
    bool queued = false;
  };

  // The ground of a music card (the card minus the inset): album colours, record and cover. Reads the art file.
  [[nodiscard]] Raster paintMusic(const MusicPaint& paint, desktop_widgets::WidgetSize size, float pixelsPerUnit);

  enum class MediaGlyph : std::uint8_t { Previous, Play, Pause, Next };

  // A media control symbol of the mockup, `units` square: white fading downwards, or dark on the white button.
  [[nodiscard]] Raster paintMediaGlyph(MediaGlyph glyph, float units, float pixelsPerUnit, bool onWhite);

  // Where the day's timeline lies on a medium card: its hours from left to right, and its marks.
  inline constexpr float kTimelineX = 28.0F;
  inline constexpr float kTimelineWidth = 280.0F;
  inline constexpr float kTimelineY = 88.0F;
  inline constexpr float kTimelineHeight = 36.0F;

  struct TimelineBar {
    float from = 0.0F;
    float to = 0.0F;
    Color color;
  };

  // The ground of a medium "Your day" card: the ruler over `hours` hours and the events on it.
  [[nodiscard]] Raster paintDayTimeline(const std::vector<TimelineBar>& bars, int hours, float pixelsPerUnit);

  // Where the day curve lies on a large battery card, `height` units down from its top.
  inline constexpr float kChargeX = 20.0F;
  inline constexpr float kChargeY = 92.0F;
  inline constexpr float kChargeWidth = 296.0F;
  inline constexpr float kChargeHeight = 72.0F;

  // The ground of a large battery card: the level over the past, where it leads, and now.
  [[nodiscard]] Raster paintBatteryCurve(const BatteryCurve& curve, float height, float pixelsPerUnit);

  // The height of the System card's dials, and the middle of dial `index` of `count`.
  inline constexpr float kSystemDialY = 56.0F;
  [[nodiscard]] float systemDialX(std::size_t index, std::size_t count);
  // The ground of a medium or large System card: a dial per meter and, on the large one, the last readings.
  [[nodiscard]] Raster paintSystem(const SystemCardData& card, desktop_widgets::WidgetSize size, float pixelsPerUnit);

  // The middle and the radius of clock `index` of `count` on a world clock card.
  struct DialPlace {
    float x = 0.0F;
    float y = 0.0F;
    float radius = 0.0F;
  };
  [[nodiscard]] DialPlace dialPlace(std::size_t index, std::size_t count);
  // The ground of a world clock card: one clock small, more of them side by side on the medium card.
  [[nodiscard]] Raster
  paintDials(const std::vector<WorldClockFace>& faces, desktop_widgets::WidgetSize size, float pixelsPerUnit);

  // The Focus card's amber glow around its tick `tick` of 60, the whole card square at half a pixel per unit.
  [[nodiscard]] Raster paintFocusGlow(int tick);

} // namespace desktop_cards
