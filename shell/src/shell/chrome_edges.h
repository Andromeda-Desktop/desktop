#pragma once

#include <cstdint>

struct Config;
struct WaylandOutput;

namespace shell {

  // The rows and columns of an output that the bars and the dock keep for themselves.
  struct ChromeEdges {
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::int32_t right = 0;
    std::int32_t bottom = 0;
  };

  [[nodiscard]] ChromeEdges chromeEdges(const Config& config, const WaylandOutput& output);

} // namespace shell
