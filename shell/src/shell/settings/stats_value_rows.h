#pragma once

#include "config/override_value.h"

#include <functional>
#include <string>
#include <vector>

class Flex;

namespace settings {

  struct StatsValueRows {
    std::vector<std::string> keys; // what shows, in its order
    bool game = false;             // the set for games, which can show the frame rate
    std::vector<std::string> path;
    float scale = 1.0F;
    std::function<void(std::vector<std::string>, ConfigOverrideValue)> setOverride;
    std::function<void()> changed;
  };

  // `card` is already in its parent, which takes the footnote of a full list.
  void addStatsValueRows(Flex& card, const StatsValueRows& rows);

} // namespace settings
