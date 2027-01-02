#pragma once

#include "document_model.h"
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

  // Pixels for a node that is built without a renderer, as in a popover: they are uploaded with the next layout.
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

    // Until there are pixels, a texture of someone else's stands there, at `box` in this node and cut to it.
    void stand(TextureHandle texture, const RectF& box) {
      setClipChildren(true);
      auto image = ui::image({.fit = ImageFit::Stretch, .width = box.x1 - box.x0, .height = box.y1 - box.y0});
      image->setPosition(box.x0, box.y0);
      m_stand = static_cast<Image*>(addChild(std::move(image)));
      m_standing = texture;
      markLayoutDirty();
    }
    [[nodiscard]] const std::optional<TextureHandle>& stands() const { return m_standing; }
    void standNow(Renderer& renderer, TextureHandle texture) {
      if (texture.valid() && texture.generation == renderer.textureManager().generation()) {
        m_standing = texture;
        m_stand->setExternalTexture(renderer, texture);
      } else if (m_stand != nullptr) {
        m_standing.reset();
        (void)removeChild(std::exchange(m_stand, nullptr));
      }
    }

  protected:
    void doLayout(Renderer& renderer) override {
      if (m_standing) {
        standNow(renderer, *m_standing);
      }
      if (std::exchange(m_new, false)) {
        m_image->setForegroundTint(m_ink);
        if (m_pixels.empty()) {
          m_image->clear(renderer);
        } else if (m_image->setSourceRaw(renderer, m_pixels.data(), m_pixels.size(), m_width, m_height, m_width * 4,
                                         m_ink ? PixmapFormat::RGBA : PixmapFormat::BGRA)) {
          standNow(renderer, {});
        }
        m_pixels.clear();
      }
      Node::doLayout(renderer);
    }

  private:
    Image* m_image = nullptr;
    Image* m_stand = nullptr;
    std::optional<TextureHandle> m_standing;
    std::vector<std::uint8_t> m_pixels;
    int m_width = 0;
    int m_height = 0;
    std::optional<ColorSpec> m_ink;
    bool m_new = false;
  };

} // namespace viewer
