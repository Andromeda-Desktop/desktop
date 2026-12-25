#pragma once

#include "shell/live_activity/stats_pick.h"

#include <memory>
#include <vector>

class Box;
class Glyph;
class Node;

// The symbol before a value of the stats pill: a chip, a memory bar, a graphics card or a thermometer that fills up to
// the real level, so the symbol says both what the number is and how much that is. The network's speed has no top, so
// its two arrows are only a symbol. Drawn on whole pixels: 14 high, and as wide as width().
class StatsSymbol {
public:
  StatsSymbol(stats_pick::Metric metric, float scale);

  // The node the owner places; the symbol must outlive it.
  [[nodiscard]] std::unique_ptr<Node> takeRoot();
  [[nodiscard]] float width() const noexcept { return m_width; }
  [[nodiscard]] float height() const noexcept { return m_height; }
  // `level` from 0 to 1. Hot: in the warning colour.
  void set(float level, bool hot);

private:
  // Where the level stands: `box` inside a clip of `length` along its axis.
  struct Tank {
    Box* fill = nullptr;
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
    bool sideways = false;
  };

  Box* solid(float x, float y, float width, float height, float radius);
  void tank(float x, float y, float width, float height, float topRadius, float bottomRadius, bool sideways);

  float m_scale = 1.0F;
  float m_width = 0.0F;
  float m_height = 0.0F;
  std::unique_ptr<Node> m_owned;
  Node* m_root = nullptr;
  std::vector<Box*> m_solid; // the parts that never empty
  Tank m_tank;
  Glyph* m_glyph = nullptr;
};
