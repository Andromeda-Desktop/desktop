#pragma once

#include <cstdint>
#include <format>
#include <string>

// "812 MB", from one gigabyte on "1.4 GB".
[[nodiscard]] inline std::string memoryText(std::uint64_t bytes) {
  const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
  return mb >= 1024.0 ? std::format("{:.1f} GB", mb / 1024.0) : std::format("{:.0f} MB", mb);
}
