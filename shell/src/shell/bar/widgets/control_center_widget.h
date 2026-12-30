#pragma once

#include "design_tokens.h"
#include "shell/bar/widget.h"
#include "shell/bar/widget_custom_image.h"
#include "tokens/island.h"

#include <cstdint>
#include <string>

class Glyph;
class Image;
struct wl_output;


class ControlCenterWidget : public Widget {
public:
  struct Options {
    std::string glyph = "andromeda-logo";
    std::string customImage;
    bool customImageColorize = false;
    int cellSize = static_cast<int>(Tokens::componentIslandCell);
  };

  ControlCenterWidget(wl_output* output, Options options);

  void create() override;

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  std::string m_barGlyphId;
  WidgetCustomImage m_customImage;
  int m_cellSize = 0;
  Glyph* m_glyph = nullptr;
  Image* m_image = nullptr;
};
