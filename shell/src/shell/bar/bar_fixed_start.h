#pragma once

#include "design_tokens.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

// Where the Start button of the Windows taskbar sits. Only the bar's width sets it, never what is open: a button the
// user is about to click must not move because an app opened. The width left of Start is a whole number of equal places
// for live content; the apps grow from Start towards the status group.
namespace bar_fixed_start {

  // Logical px, before the bar's content scale.
  inline constexpr float kLead = 12.0F;         // screen edge to the first place
  inline constexpr float kPlace = 160.0F;       // one place: a 40 lead cell, two text lines, a 28 button; as wide as every live pill
  inline const float& kDot = Tokens::sizeControlL; // a place without words
  inline const float& kGap = Tokens::spaceP8;       // between places
  inline const float& kStartGap = Tokens::spaceP16; // the last place to Start: another group
  inline constexpr int kMaxPlaces = 4;
  inline constexpr float kStatusRoom = 440.0F;  // tray with three icons, tools, status, clock, bell, Show Desktop
  inline constexpr float kAppRoom = 8.0F * 44.0F; // app buttons that always fit before the strip folds
  inline constexpr float kSearchPillFrom = 1800.0F; // narrower bars show search as a cell
  inline constexpr std::string_view kStats = "stats";             // what the layout has left of Start: the first place,
  inline constexpr std::string_view kBeforeStart = "live_places"; // and all the others

  // The Windows layout's own row: its live places left of Start, with the stats before them or not, Start at the head of the center lane, the apps after it.
  // A bar whose user put something else there stays centred, as it was.
  [[nodiscard]] inline bool applies(const std::vector<std::string>& start, const std::vector<std::string>& center) {
    const bool own = !start.empty() && start.size() <= 2 && start.back() == kBeforeStart
        && (start.size() == 1 || start.front() == kStats);
    return own && !center.empty() && center.front() == "start"
        && std::ranges::contains(center, "windows_taskbar");
  }

  struct Layout {
    int places = 0;
    bool dot = false;   // no room for a place: one cell with a symbol stands in, and opens the card of everything live
    float start = 0.0F; // of the Start button, from the bar's leading edge
  };

  // `heads`: the width of Start, search and Task View with their gaps, up to the first app button.
  [[nodiscard]] inline Layout layout(float barWidth, float heads, float scale) {
    const float s = std::max(0.1F, scale);
    const float step = kPlace + kGap;
    const float width = barWidth / s;
    const float head = heads / s;
    const float room = width - kLead - kStatusRoom - head - kAppRoom - (kStartGap - kGap);
    const int places = std::clamp(static_cast<int>(std::floor(room / step)), 0, kMaxPlaces);
    const bool dot = places == 0 && room >= kDot + kGap;
    const float afterPlaces = places > 0 ? kLead + static_cast<float>(places) * step - kGap + kStartGap
        : dot                            ? kLead + kDot + kStartGap
                                         : kLead;
    // A wide bar has more room than its places need: Start then sits where eight apps would be centred.
    const float centred = (width - head - kAppRoom) * 0.5F;
    const float start = places == kMaxPlaces ? std::max(afterPlaces, centred) : afterPlaces;
    return {.places = places, .dot = dot, .start = std::round(start * s)};
  }

  [[nodiscard]] inline bool compactSearch(float barWidth, float scale) {
    return barWidth / std::max(0.1F, scale) < kSearchPillFrom;
  }

} // namespace bar_fixed_start
