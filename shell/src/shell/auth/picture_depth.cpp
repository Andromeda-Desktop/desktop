#include "shell/auth/picture_depth.h"

#include "render/core/renderer.h"
#include "render/core/texture_handle.h"
#include "render/scene/node.h"
#include "ui/controls/image.h"

#include <cmath>
#include <utility>

PictureDepth::PictureDepth(std::unique_ptr<ClockDepth> depth) : m_depth(std::move(depth)) {}

PictureDepth::~PictureDepth() = default;

void PictureDepth::sync(Renderer& renderer, const ClockBackdrop& backdrop, std::span<Image* const> pictures) {
  DepthBox box;
  if (!pictures.empty()) {
    const Image& picture = *pictures.front();
    float left = 0.0F;
    float top = 0.0F;
    float right = 0.0F;
    float bottom = 0.0F;
    Node::mapToScene(&picture, 0.0F, 0.0F, left, top);
    Node::mapToScene(&picture, picture.width(), picture.height(), right, bottom);
    box.x = static_cast<int>(std::lround(left));
    box.y = static_cast<int>(std::lround(top));
    box.width = static_cast<int>(std::lround(right - left));
    box.height = static_cast<int>(std::lround(bottom - top));
  }
  // The one before is freed after the pictures have left it.
  const auto before = std::exchange(m_front, m_depth->screenFront(renderer.textureManager(), backdrop, box));
  m_screen = {
      -static_cast<float>(backdrop.originX), -static_cast<float>(backdrop.originY), backdrop.view.screenWidth,
      backdrop.view.screenHeight
  };
  cut(pictures);
}

void PictureDepth::setWhole(bool whole, std::span<Image* const> pictures) {
  if (std::exchange(m_whole, whole) != whole) {
    cut(pictures);
  }
}

void PictureDepth::drop(std::span<Image* const> pictures) {
  const auto before = std::exchange(m_front, nullptr);
  cut(pictures);
}

void PictureDepth::cut(std::span<Image* const> pictures) const {
  const TextureId front = m_front != nullptr && !m_whole ? m_front->id : TextureId{};
  for (Image* picture : pictures) {
    picture->setCutout(front, m_screen);
  }
}
