#pragma once

#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "render/core/texture_manager.h"
#include "ui/builders.h"
#include "ui/controls/image.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace viewer {

  // Pixels in a popover, whose content is built without a renderer: they are uploaded with the next layout.
  class PictureNode final : public Node {
  public:
    PictureNode(float width, float height, ImageFit fit, float radius = 0.0F) {
      auto image = ui::image({.fit = fit, .radius = radius, .width = width, .height = height});
      m_image = static_cast<Image*>(addChild(std::move(image)));
      setSize(width, height);
    }

    // Rows of width * 4 bytes, premultiplied. With `ink` the colours are left out: the picture is a stencil for it.
    void show(std::vector<std::uint8_t> pixels, std::uint32_t width, std::uint32_t height, std::optional<ColorSpec> ink = std::nullopt) {
      m_pixels = std::move(pixels);
      m_width = static_cast<int>(width);
      m_height = static_cast<int>(height);
      m_ink = ink;
      m_new = true;
      markLayoutDirty();
    }

  protected:
    void doLayout(Renderer& renderer) override {
      if (std::exchange(m_new, false)) {
        m_image->setForegroundTint(m_ink);
        if (m_pixels.empty()) {
          m_image->clear(renderer);
        } else {
          m_image->setSourceRaw(renderer, m_pixels.data(), m_pixels.size(), m_width, m_height, m_width * 4,
                                m_ink ? PixmapFormat::RGBA : PixmapFormat::BGRA);
        }
        m_pixels.clear();
      }
      Node::doLayout(renderer);
    }

  private:
    Image* m_image = nullptr;
    std::vector<std::uint8_t> m_pixels;
    int m_width = 0;
    int m_height = 0;
    std::optional<ColorSpec> m_ink;
    bool m_new = false;
  };

} // namespace viewer
