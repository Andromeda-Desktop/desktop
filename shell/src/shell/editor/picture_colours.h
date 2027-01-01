#pragma once

#include "render/core/color.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>

namespace editor {

  inline constexpr std::size_t kPictureColours = 6;
  using PictureColours = std::array<Color, kPictureColours>;

  // Inks that go with a picture: white, a light tint of each of its two main colours, the two colours themselves, and
  // its dark. A picture without colour gives greys with a breath of warmth. `rgba`: 4 bytes a pixel.
  [[nodiscard]] PictureColours pictureColours(std::span<const std::uint8_t> rgba);
  // Reads the file; the colours of an even grey where it cannot. Blocks: for a worker thread.
  [[nodiscard]] PictureColours pictureColoursOf(const std::string& file);

} // namespace editor
