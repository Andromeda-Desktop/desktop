#pragma once

#include "render/core/glass_shape.h"
#include "render/core/image_file_loader.h"
#include "render/core/renderer.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

// Where the time goes in a picture (rulebook 9.15, layout "picture"): large and calm, partly behind what stands in
// front where that leaves every minute readable, else over the calmest open part.

// The picture as one screen shows it, in square-ish cells, top row first.
struct SpotScene {
  int columns = 0;
  int rows = 0;
  // sRGB grey.
  std::vector<std::uint8_t> luma;
  // 255 = stands in front; empty = nothing does.
  std::vector<std::uint8_t> front;
  [[nodiscard]] bool empty() const noexcept { return luma.empty(); }
};

// Rows of the scene that clockSpot() works on; its cells are a screen height / kSpotRows high.
inline constexpr int kSpotRows = 135;

// A coarse picture grid over the screen as a scene of kSpotRows rows with nothing in front.
[[nodiscard]] SpotScene spotScene(const LumaGrid& screen, float sw, float sh);

// One way to draw the clock's lines, with its letters drawn once at `unit` font pixels. Lengths are in em of
// ClockPlacement::size.
struct ClockCut {
  // The look that goes with it (ClockState).
  int weight = 0;
  std::string variations;

  struct Slot {
    // From the line's left edge to the letter's origin.
    float x = 0.0F;
    // The digits that can stand here, one bit each; 0 = the mark between hours and minutes.
    std::uint16_t digits = 0;
  };
  struct Line {
    std::vector<Slot> slots;
    float width = 0.0F;
    // The baseline from the block's top.
    float baseline = 0.0F;
  };
  std::vector<Line> lines;
  // 0 to 9, then the mark. All empty: a clock that is no row of digits, which stays whole; it fills `width` x `height`.
  std::array<TextAlphaRaster, 11> glyphs;
  float unit = 1.0F;
  // Vertical scale of the letters about their baseline's line.
  float stretch = 1.0F;
  // The block, and the ink of the digits in it.
  float width = 0.0F;
  float height = 1.0F;
  float inkTop = 0.0F;
  float inkBottom = 1.0F;
};

// The date ends above this share of the screen's height, where the field comes.
inline constexpr float kClockDateLowest = 0.76F;

struct ClockSpotInput {
  // On the screen, in surface px.
  float sw = 0.0F;
  float sh = 0.0F;
  // The first is the one the others vary; each is tried.
  std::vector<ClockCut> cuts;
  // The picture can be drawn in front of this clock.
  bool behind = true;
  // A clock size to keep; 0 = the largest that suits the picture.
  float size = 0.0F;
  // The middle of the digits, where the user put them; the first cut goes there.
  std::optional<std::pair<float, float>> at;
  // The band the digits keep to.
  float top = 0.0F;
  float bottom = 0.0F;
  // The date's text; 0 = no date.
  float dateWidth = 0.0F;
  float dateHeight = 0.0F;
  // From the date to the digits.
  float dateGap = 0.0F;
  // Whether the time stays readable where it goes behind something: asked for a few places, the best first, with the
  // clock drawn there (each digit place showing 0, then 1 to 9). Unset = everywhere that the scene allows.
  std::function<bool(std::span<const GlassCoverage> every)> reads;
};

struct ClockSpot {
  // Behind: the picture stands in front of part of it; Open: nothing does; Over: something should, and the clock is
  // drawn over it whole.
  enum class Kind : std::uint8_t { None, Behind, Open, Over };
  Kind kind = Kind::None;
  // Index into ClockSpotInput::cuts.
  std::size_t cut = 0;
  // The clock's middle, the top of its block and its size.
  float x = 0.0F;
  float y = 0.0F;
  float size = 0.0F;
  // The date's middle and top.
  float dateX = 0.0F;
  float dateY = 0.0F;
  // The mean grey behind the date and how busy it is there, both 0 to 1.
  float dateGrey = 0.0F;
  float dateDetail = 0.0F;
  bool operator==(const ClockSpot&) const = default;
};

// Runs on any thread.
[[nodiscard]] ClockSpot clockSpot(const SpotScene& scene, const ClockSpotInput& input);
