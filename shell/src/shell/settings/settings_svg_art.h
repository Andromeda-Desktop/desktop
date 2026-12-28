#pragma once

#include "core/signal.h"
#include "render/core/renderer.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/palette.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace settings {

  // An SVG drawing rasterised at layout. `draw` builds the document for a size in pixels; it runs again when the size,
  // the render scale or the palette (theme, accent) changes. It takes no pointer hits: a model drawn past its tile
  // would otherwise catch the presses meant for the tile under it.
  class SvgArt final : public Flex {
  public:
    using Draw = std::function<std::string(float width, float height)>;

    SvgArt(Draw draw, float width, float height) : m_draw(std::move(draw)) {
      setParticipatesInLayout(false);
      setHitTestVisible(false);
      auto image = std::make_unique<Image>();
      image->setFit(ImageFit::Stretch);
      m_image = image.get();
      addChild(std::move(image));
      resize(width, height);
      m_paletteConn = paletteChanged().connect([this] { redraw(); });
    }

    // Draws again at the next layout, for a state the drawing reads (hover, drag).
    void redraw() {
      m_stale = true;
      markLayoutDirty();
    }

    void resize(float width, float height) {
      setSize(width, height);
      setMinWidth(width);
      setMinHeight(height);
      m_image->setSize(width, height);
    }

  protected:
    void doLayout(Renderer& renderer) override {
      const float renderScale = renderer.renderScale();
      if (m_stale || renderScale != m_renderScale || width() != m_drawnWidth || height() != m_drawnHeight) {
        m_stale = false;
        m_renderScale = renderScale;
        m_drawnWidth = width();
        m_drawnHeight = height();
        (void)m_image->load(
            renderer, "data:image/svg+xml," + m_draw(width(), height()),
            {.targetSize = static_cast<int>(std::ceil(std::max(width(), height()))), .mipmap = true}
        );
      }
      Flex::doLayout(renderer);
    }

  private:
    Draw m_draw;
    Image* m_image = nullptr;
    bool m_stale = true;
    float m_renderScale = 0.0F;
    float m_drawnWidth = 0.0F;
    float m_drawnHeight = 0.0F;
    Signal<>::ScopedConnection m_paletteConn;
  };

} // namespace settings
