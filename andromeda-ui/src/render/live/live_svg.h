#pragma once

#include "render/live/live_scene.h"

#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

// Reads an SVG whose parts move by SMIL (animateTransform, and animate of the opacity, repeated without end) into a
// scene that is cheap to play. librsvg draws each part once; a moving part made of plain lines, circles and ellipses
// stays lines, so it is crisp at any turn and holds no texture. Everything else an SVG can animate stands still, as
// it does in a viewer without animation. The file is data: no script runs, and nothing outside it is opened.
namespace live {

  struct SvgLimits {
    std::size_t fileBytes = std::size_t{16} * 1024 * 1024;
    std::size_t elements = 200000;
    std::size_t depth = 64;
    std::size_t pictures = 24; // separate pictures; the steady ones between two moving parts are one
    std::size_t lineParts = 1024;
    std::size_t vertices = 1000000;
    std::size_t keys = 100000; // what each frame may look at: the key times of every motion, once for each part it moves
    float screens = 4.0F; // of pixels in all the pictures, before they get coarser
  };

  // For a screen of width x height pixels that the drawing covers. Null when nothing in it moves. Blocks: run it on a
  // worker.
  [[nodiscard]] std::expected<std::shared_ptr<const Scene>, std::string>
  readSvg(std::string_view text, int width, int height, const SvgLimits& limits = {});
  [[nodiscard]] std::expected<std::shared_ptr<const Scene>, std::string>
  readSvgFile(const std::filesystem::path& path, int width, int height, const SvgLimits& limits = {});

} // namespace live
