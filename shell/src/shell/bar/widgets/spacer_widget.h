#pragma once

#include "shell/bar/widget.h"

class Box;

class SpacerWidget : public Widget {
public:
  struct Options {
    int length = 20;
    // Draws the island divider (a 1 px label_3 line) instead of empty space; the bar keeps its gaps around it.
    bool line = false;
    // Room before the line, for a row whose own gap is too small to set two groups apart. What follows the line has an
    // inset of its own.
    float lead = 0.0F;
    // Splits an islands lane into separate islands; takes the extent the bar gives it and no space otherwise.
    bool islandBreak = false;
    // An island break around the center clock, which is not the bar's own: it keeps the clock's room between them.
    bool clockRoom = false;
  };

  SpacerWidget(bool verticalBar, Options options);

  void create() override;

  bool noGapAroundMe() const noexcept override { return m_line == nullptr; }
  bool isBarClickThrough() const noexcept override { return true; }

  [[nodiscard]] bool isDivider() const noexcept { return m_drawLine; }
  [[nodiscard]] bool isIslandBreak() const noexcept { return m_islandBreak; }
  [[nodiscard]] bool keepsClockRoom() const noexcept { return m_clockRoom; }
  // Main-axis extent of an island break; 0 hides it. Returns whether it changed.
  bool setBreakExtent(float extent) noexcept;

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  float m_fixedLength;
  float m_lead = 0.0F;
  float m_breakExtent = 0.0F;
  bool m_islandBreak = false;
  bool m_clockRoom = false;
  bool m_drawLine = false;
  Box* m_line = nullptr;
  bool m_verticalBar = false;
};
