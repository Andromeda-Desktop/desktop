#pragma once

#include "shell/live_activity/stats_pick.h"

#include <memory>

class Glyph;
class Node;

// The symbol before a value of the stats: it says what the number is, `size` square times the scale.
class StatsSymbol {
public:
  StatsSymbol(stats_pick::Metric metric, float size, float scale);

  // Its name in the symbol set.
  [[nodiscard]] static const char* glyphName(stats_pick::Metric metric);

  // The node the owner places; the symbol must outlive it.
  [[nodiscard]] std::unique_ptr<Node> takeRoot();
  [[nodiscard]] float width() const noexcept { return m_size; }
  [[nodiscard]] float height() const noexcept { return m_size; }
  // Hot: in the warning colour.
  void set(bool hot);

private:
  float m_size = 0.0F;
  std::unique_ptr<Node> m_owned;
  Glyph* m_glyph = nullptr;
};
