#pragma once

#include <string>
#include <vector>

class Node;

// A text, symbol or control that shows only in part, though nothing scrolls it into view, or two texts of one row that
// lie over each other.
struct CutContent {
  enum class Edge : unsigned char { Surface, Parent, Neighbour };
  Edge edge = Edge::Surface;
  std::string what;
  // How far it runs past that edge, or over its neighbour, and where it starts; surface-local logical pixels.
  float past = 0.0F;
  float x = 0.0F;
  float y = 0.0F;
};

// For tests (DESK_LAYOUT_STRICT=1): what the laid-out scene cuts at the edge of its surface, or at a parent that clips
// and does not scroll. A text a parent scrolls by itself (a marquee, a text field) is left out, and so is what lies
// wholly outside: it is parked there.
[[nodiscard]] std::vector<CutContent> cutContent(const Node& root, float width, float height);
