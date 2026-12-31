#pragma once

#include "render/core/image_file_loader.h"
#include "shell/auth/auth_clock.h"
#include "shell/auth/clock_depth.h"
#include "shell/auth/clock_spot.h"
#include "shell/auth/clock_style.h"
#include "wallpaper/depth_front.h"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

class Renderer;

// The search for the clock's place in the picture (Picture layout), for the lock screen and the login screen.
struct ClockWant {
  // Its picture's foreground counts; an empty path = nothing stands in front.
  ClockBackdrop backdrop;
  // The picture's brightness over the screen, for a picture without a mask.
  LumaGrid luma;
  float sw = 0.0F;
  float sh = 0.0F;
  float scale = 1.0F;
  // Surface px; 0 = what suits the picture.
  float size = 0.0F;
  // Where the user put it.
  std::optional<ClockAt> at = std::nullopt;
  bool reasonCard = false;
  // The clock may stand behind something (lockscreen.clock_depth).
  bool depth = true;
};

// The look of a clock that goes with one of its cuts.
struct ClockLook {
  int weight = 0;
  std::string variations;
};

// One search: the letters are shaped when it is made, everything else is done by `run`, on any thread.
struct ClockSearch {
  using Reads = std::function<bool(std::span<const GlassCoverage> every)>;
  std::function<ClockSpot(const SpotScene& scene, Reads reads)> run;
  // The look of each cut that ClockSpot::cut names.
  std::vector<ClockLook> looks;
};
[[nodiscard]] ClockSearch
clockSearch(Renderer& renderer, const ClockState& state, const AuthClockOptions& options, const ClockWant& want);

// Runs `search` over the picture of `mask` with what stands in front in it; null = ClockWant::luma alone.
[[nodiscard]] ClockSpot placeClock(const DepthMask* mask, const ClockWant& want, const ClockSearch& search);
