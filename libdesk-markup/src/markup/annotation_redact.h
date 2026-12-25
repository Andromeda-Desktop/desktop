#pragma once

#include <cstdint>
#include <span>
#include <vector>

// What the blur mark puts over a part of a picture. A real blur can be undone,
// and letters can be guessed from one or from a mosaic. This only looks like
// one: it keeps the rough color of large cells and how busy the part is, both
// in 16 steps, and draws soft shapes of its own from `seed`.
namespace markup {

  // cairo ARGB32: premultiplied, opaque or not.
  struct ArgbView {
    const std::uint32_t* pixels = nullptr;
    int width = 0;
    int height = 0;
    int stride = 0; // pixels
  };
  struct PixelRect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool operator==(const PixelRect&) const = default;
  };

  struct Redaction {
    // Each pixel stands for step x step pixels of the part.
    int step = 1;
    int width = 0;
    int height = 0;
    std::vector<std::uint32_t> pixels; // ARGB32, tightly packed
  };

  // `grain` is the size of the soft shapes and `cell` the smallest cell that
  // keeps its color, both in picture pixels. The part may reach past the picture;
  // nothing for one that lies outside.
  [[nodiscard]] Redaction
  redact(const ArgbView& picture, PixelRect part, double grain, double cell, std::uint32_t seed);

} // namespace markup
