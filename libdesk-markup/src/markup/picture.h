#pragma once

#include <cstdint>
#include <vector>

namespace markup {

  // Straight (not premultiplied) RGBA, 8 bits each, rows without gaps, top row
  // first.
  struct Picture {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
  };

} // namespace markup
