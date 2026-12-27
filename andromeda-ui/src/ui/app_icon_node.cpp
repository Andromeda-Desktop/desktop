#include "render/core/renderer.h"
#include "ui/app_icon.h"
#include "ui/controls/image.h"

#include <cmath>
#include <memory>

AppIconNode::AppIconNode(std::string path, float size) : m_path(std::move(path)), m_size(size) {
  m_image = static_cast<Image*>(addChild(std::make_unique<Image>()));
  m_image->setSize(size, size);
  setSize(size, size);
}

void AppIconNode::doLayout(Renderer& renderer) {
  const int px = static_cast<int>(std::ceil(m_size * renderer.renderScale()));
  if (px != m_loadedPx && !m_path.empty()) {
    (void)m_image->load(renderer, m_path, {.targetSize = px});
    m_loadedPx = px;
  }
  m_image->setSize(m_size, m_size);
  m_image->layout(renderer);
}
