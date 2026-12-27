#include "cover_art.h"

#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <cmath>
#include <string>

CoverArt::CoverArt(float scale, bool round) : m_round(round) {
  const float radius = Style::scaledRadiusSm(scale);
  m_plate = static_cast<Box*>(addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Fill1), .radius = radius})));
  m_glyph = static_cast<Glyph*>(
      addChild(ui::glyph({.glyph = std::string("disc"), .color = colorSpecFromRole(ColorRole::Label3)}))
  );
  m_image = static_cast<Image*>(addChild(ui::image({.fit = ImageFit::Cover, .radius = radius})));
}

void CoverArt::show(Renderer& renderer, const std::filesystem::path& path, float size) {
  setSize(size, size);
  if (path == m_path && size == m_size) {
    return;
  }
  m_path = path;
  m_size = size;
  m_glyph->setGlyphSize(std::round(size * 0.3F));
  if (m_round) {
    m_plate->setRadius(size / 2.0F);
    m_image->setRadius(size / 2.0F);
  }
  m_glyph->setVisible(path.empty());
  m_image->setVisible(!path.empty());
  if (path.empty()) {
    m_image->clear(renderer);
  } else {
    (void)m_image->load(renderer, path.string(), {.targetSize = static_cast<int>(size), .mipmap = true});
  }
}

void CoverArt::doLayout(Renderer& renderer) {
  m_plate->setSize(width(), height());
  m_image->setSize(width(), height());
  Node::doLayout(renderer);
  m_glyph->setPosition(std::round((width() - m_glyph->width()) / 2.0F), std::round((height() - m_glyph->height()) / 2.0F));
}
