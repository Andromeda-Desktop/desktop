#pragma once

#include "render/core/mat3.h"
#include "render/core/texture_handle.h"

#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

// Parts of a grid draw, bottom up: the background fill, cell backgrounds, text (then the cursor).
enum TerminalGridPhase : std::uint8_t {
  kTerminalGridFill = 1 << 0,
  kTerminalGridBackgrounds = 1 << 1,
  kTerminalGridText = 1 << 2,
  kTerminalGridAll = kTerminalGridFill | kTerminalGridBackgrounds | kTerminalGridText,
};

// One corner of a cell quad.
struct TerminalGridVertex {
  std::int16_t x = 0; // device px from the row's first cell
  std::int16_t y = 0;
  std::uint16_t u = 0; // atlas px
  std::uint16_t v = 0;
  std::array<std::uint8_t, 4> color{}; // straight rgba
};

// Four corners per quad: top left, top right, bottom left, bottom right.
using TerminalGridQuads = std::vector<TerminalGridVertex>;

struct TerminalGridRow {
  TerminalGridQuads backgrounds; // and the lines under, over and through the text
  TerminalGridQuads text;
  int top = 0; // device px the quads reach from the row's top, bottom excluded; equal when there are none
  int bottom = 0;
};

// One frame of a terminal cell grid.
struct TerminalGridDraw {
  float width = 0.0F; // node size; the background fills it
  float height = 0.0F;
  float background[4] = {0.0F, 0.0F, 0.0F, 1.0F}; // premultiplied rgba
  TextureId atlas;
  int atlasWidth = 0;
  int atlasHeight = 0;
  std::span<const TerminalGridRow> rows;
  int rowHeight = 0;                       // device px
  const TerminalGridRow* cursor = nullptr; // drawn over the text
  int cursorRow = 0;
  // The part of the grid that shows, in device px from cell (0, 0): rows that miss it are not sent to the GPU.
  float areaTop = -std::numeric_limits<float>::infinity();
  float areaBottom = std::numeric_limits<float>::infinity();
  float surfaceWidth = 0.0F;
  float surfaceHeight = 0.0F;
  Mat3 transform = Mat3::identity();     // the fill
  Mat3 cellTransform = Mat3::identity(); // the quads: device px from cell (0, 0) to surface px
  float opacity = 1.0F;
  std::uint8_t phases = kTerminalGridAll; // TerminalGridPhase bits to draw
};
