#pragma once

#include "shell/bar/widget.h"
#include "shell/bar/widget_custom_image.h"

#include <cstdint>
#include <string>
#include <utility>

class Box;
class CompositorPlatform;
class Glyph;
class Image;
class Label;
class Node;

class LauncherWidget : public Widget {
public:
  struct Options {
    std::string glyph = "search";
    std::string customImage;
    bool customImageColorize = false;
    // Logical px; 0 = the bar glyph size.
    int iconSize = 0;
    // Logical px square the icon centres in; 0 = the icon's own size. The Start button matches the taskbar cells.
    int cellSize = 0;
    // Logical px; > 0 draws a search pill this wide: the glyph and "Search" in a capsule (Windows taskbar).
    int pillWidth = 0;
  };

  // The surface a tap opens; the button stays lit while it is open.
  enum class Target : std::uint8_t { Launcher, Overview };

  LauncherWidget(const CompositorPlatform& platform, Target target, Options options);

  void create() override;
  // True when it changed: lay the widget out.
  [[nodiscard]] bool compactSearch(bool compact) { return std::exchange(m_compactSearch, compact) != compact; }
  [[nodiscard]] float searchWidth() const { return m_pillWidth * m_contentScale; }

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  void fitCell(Node& node, Node& icon) const;
  [[nodiscard]] bool targetOpen() const;
  const CompositorPlatform& m_platform;
  Target m_target;
  std::string m_barGlyphId;
  WidgetCustomImage m_customImage;
  int m_iconSize = 0;
  int m_cellSize = 0;
  int m_pillWidth = 0;
  Label* m_label = nullptr;
  bool m_compactSearch = false;
  bool m_pillOpen = false;
  Box* m_lens = nullptr;
  Glyph* m_glyph = nullptr;
  Image* m_image = nullptr;
};
