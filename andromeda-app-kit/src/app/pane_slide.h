#pragma once

#include <cstdint>

class Flex;
class Node;

// A pane beside a sliding sidebar: its layout is the one it ends the slide with, and its plane, its clip and the end of
// its header follow the width on screen.
struct SlidingPane {
  Flex* pane = nullptr;   // the plane with the pane's fill, edge and radii
  Flex* header = nullptr; // the row on top; null: none, or the caller lays it out at the shown width
  const Node* trail = nullptr; // the first header child that stays at the pane's trailing edge; null: none does
  Flex* holder = nullptr; // clips the content under the header
};

// Where the content stays while its pane changes width.
enum class PaneContent : std::uint8_t {
  Leading, // travels with the pane's leading edge
  Centred, // keeps its middle in the pane's middle
  Placed,  // laid itself out for the shown width
};

// Moves what a row holds before its growing child by `leading` px and what follows it by `trailing` px; the row's frame
// is the caller's. `trail` (may be null) trails with all after it even when no child before it grows.
void slideRow(Flex& row, float leading, float trailing, const Node* trail = nullptr);

// Shows a pane that is `laid` px wide at `shown` px.
void showPaneWidth(const SlidingPane& pane, float laid, float shown, PaneContent content);
