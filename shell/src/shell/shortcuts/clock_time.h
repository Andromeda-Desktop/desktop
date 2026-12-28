#pragma once

#include <chrono>
#include <ctime>
#include <format>
#include <string>

namespace control_center {

  // "18:05": the local time a mode of the control center ends or starts.
  [[nodiscard]] inline std::string clockTime(std::chrono::system_clock::time_point at) {
    const std::time_t t = std::chrono::system_clock::to_time_t(at);
    std::tm local{};
    localtime_r(&t, &local);
    return std::format("{}:{:02}", local.tm_hour, local.tm_min);
  }

} // namespace control_center
