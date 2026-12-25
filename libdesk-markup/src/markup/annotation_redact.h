#pragma once

#include <cstdint>
#include <span>
#include <vector>

// What the blur mark puts over a part of a picture. A real blur can be undone,
// and short codes can be guessed from one, from a mosaic or from a few rough
// colors. This only looks like one: no pixel below it is ever read. Its colors
// come from the pixels around it, which stay visible, and its soft shapes from
// `seed`.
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

  // `grain` is the size of the soft shapes and `cell` the length along the edge
  // that shares one color, both in picture pixels. Pixels outside `shown` or in
  // one of the `covered` parts (other blurs) are not read either: they are gone
  // from the finished picture. The part may reach past the picture; nothing for
  // one that lies outside.
  [[nodiscard]] Redaction redact(
      const ArgbView& picture, PixelRect part, double grain, double cell, std::uint32_t seed, PixelRect shown,
      std::span<const PixelRect> covered = {}
  );

} // namespace markup
