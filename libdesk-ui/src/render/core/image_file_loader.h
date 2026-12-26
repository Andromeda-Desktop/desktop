#pragma once

#include "render/core/color.h"
#include "render/core/texture_handle.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

class TextureManager;

// A regular file's generation, separate from the logical image path.
struct ImageFileGeneration {
  std::int64_t device = 0;
  std::int64_t inode = 0;
  std::int64_t size = 0;
  std::int64_t mtimeNs = 0;
  std::int64_t ctimeNs = 0;
  bool operator==(const ImageFileGeneration&) const = default;
};

[[nodiscard]] std::optional<ImageFileGeneration> imageFileGeneration(const std::string& path);

struct LoadedImageFile {
  std::vector<std::uint8_t> rgba;
  int width = 0;
  int height = 0;
  // Decoded dimensions before any crop/resize (SVG: rasterized size).
  int sourceWidth = 0;
  int sourceHeight = 0;
};

[[nodiscard]] std::expected<LoadedImageFile, std::string>
loadImageFile(const std::string& path, int targetSize = 0, bool centerSquareCrop = false);

// Reads one open regular file, checking its generation before and after the read.
[[nodiscard]] std::expected<LoadedImageFile, std::string>
loadVerifiedImageFile(const std::string& path, const ImageFileGeneration& generation,
                      int targetSize = 0, bool centerSquareCrop = false);

// Decodes encoded image bytes (raster or SVG) held in memory, without a path or data URI.
[[nodiscard]] std::expected<LoadedImageFile, std::string>
loadImageData(const std::vector<std::uint8_t>& data, int targetSize = 0, bool centerSquareCrop = false);

// Decodes and uploads an image file; an invalid handle when it does not load. A free function, not a TextureManager
// virtual, so binaries that never load images link no decoders.
[[nodiscard]] TextureHandle
loadTextureFile(TextureManager& textures, const std::string& path, int targetSize = 0, bool mipmap = false);

// A picture's brightness in a coarse grid, top row first: each cell is the sRGB grey with the cell's mean luminance.
struct LumaGrid {
  int columns = 0;
  int rows = 0;
  std::vector<std::uint8_t> cells;
  [[nodiscard]] bool empty() const noexcept { return cells.empty(); }
};

// Cells on a grid's longer side, at most.
inline constexpr int kLumaGridSide = 128;

// The grid of an RGBA buffer; empty without pixels.
[[nodiscard]] LumaGrid
rgbaLumaGrid(const std::vector<std::uint8_t>& rgba, int width, int height, bool bottomRowFirst = false);

// The one-cell grid of a plain colour.
[[nodiscard]] LumaGrid colorLumaGrid(const Color& color);
