#pragma once

#include "protocols/glass_material.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cstdint>

// The bar's islands and the centre island beside them are two surfaces with one ink (dsk_surface_v1 group).
inline constexpr std::uint32_t kBarInkGroup = 1;

// Hairline stroke of the glass material (--stroke) in logical pixels.
inline constexpr float kIslandStrokeWidth = 0.5F;

// Island outline width: a configured width wins; else none while edge reflection draws the rim, and with it off the
// hairline in light only, since the dark stroke (white 8 %) reads as a highlight on a dark pill (user, 2026-11-02).
[[nodiscard]] inline float islandStrokeWidth(float configured) noexcept {
  if (configured > 0.0F) {
    return configured;
  }
  const bool rim = Style::islandGlass().rim > 0.0F;
  return !rim && isResolvedLightTheme() ? kIslandStrokeWidth : 0.0F;
}

// Row: the island sits in a top or bottom bar row; Left and Right: in a vertical bar's lane, centred on the output.
enum class IslandLane : std::uint8_t { Row, Left, Right };

// The widest pill at rest, at scale 1.
inline constexpr float kCenterIslandRestMaxWidth = 280.0F;

// What the clock always gets, at scale 1: the time in either hour cycle, or the waveform and the time. Where a side
// island takes the middle of a narrow screen, the clock steps aside for it.
inline constexpr float kCenterIslandLeastWidth = 104.0F;

// The island's layout scale on a bar with this content scale.
[[nodiscard]] inline float centerIslandScale(float barScale) noexcept { return std::clamp(barScale, 0.25F, 4.0F); }

// Where the always-on center island may sit on one output: the bar row between the side islands.
struct CenterIslandSpace {
  std::int32_t edgeMargin = 0; // screen edge to the island row
  float height = 0.0F;         // height of the side islands
  // Free center width, already minus the gap to each side island. Between side islands it stops at the widest pill at
  // rest: the island follows a side island's length only while that length limits it.
  float width = 0.0F;
  bool bottom = false;
  bool end = false; // at the trailing screen edge: a full-width bar's cards, and the notifications of every bar
  std::int32_t endMargin = 0; // with `end`: what a bar takes at the trailing screen edge
  // No island bar, or center-lane widgets in its place: no rest pill, the island shows only for a banner or live
  // activity.
  bool restless = false;
  // The bar shows running things in its own live places (LivePlacesWidget) or in the pills beside the clock
  // (LivePillWidget), so the island leaves them to it; at rest it still keeps a call and a recording.
  bool livePlaces = false;
  bool besidePills = false; // the bar's own pills stand right beside the clock, which keeps to the room they leave it
  float clockRoom = 0.0F; // the widest the clock may be between them
  float glideRoom = 0.0F; // the widest an open card may be while they glide aside for it; they step back for a wider one
  std::int32_t clockOffset = 0; // the clock's middle from the middle of the bar, right of it above 0
  IslandLane lane = IslandLane::Row;
  float scale = 1.0F;             // the bar's content scale (ui_scale included): the island's layout scale
  float opacity = 1.0F;           // follows the bar's auto-hide fade
  ColorSpec border;
  float borderWidth = 0.0F;
};
