#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>

// A playback time as the Player shows it: m:ss, or h:mm:ss from one hour.
inline std::string clock(double seconds) {
  const auto total = static_cast<std::int64_t>(std::max(0.0, std::floor(seconds)));
  const auto h = total / 3600;
  const auto m = total / 60 % 60;
  const auto s = total % 60;
  return h > 0 ? std::format("{}:{:02}:{:02}", h, m, s) : std::format("{}:{:02}", m, s);
}
