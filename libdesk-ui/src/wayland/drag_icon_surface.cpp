#include "wayland/drag_icon_surface.h"

#include "wayland/wayland_connection.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/image.h"
#include "ui/controls/glyph.h"
#include "ui/palette.h"
#include "ui/style.h"

DragIconSurface::DragIconSurface(WaylandConnection& connection, std::uint32_t width, std::uint32_t height,
                                 std::int32_t bufferScale)
    : WaylandSurface(connection), m_width(width), m_height(height), m_scale(bufferScale) {}

DragIconSurface::~DragIconSurface() { m_connection.unregisterSurface(m_surface); }

bool DragIconSurface::initialize() {
  if (m_connection.compositor() == nullptr || m_width == 0 || m_height == 0 || !createWlSurface()) {
    return false;
  }
  setBufferScale(m_scale);
  setRunning(true);
  onConfigure(m_width, m_height);
  return true;
}

std::unique_ptr<Node> DragIconSurface::fileFan(Renderer& renderer, const std::vector<std::string>& previews, float side) {
  auto root = ui::node({});
  root->setSize(side, side);
  const float width = side * 0.62F;
  const float height = side * 0.74F;
  const float radius = Style::scaledRadius(Tokens::radiusR8, side / 48.0F);
  for (int i = static_cast<int>(std::min<std::size_t>(3, previews.size())); i-- > 0;) {
    auto tile = ui::box({.fill = colorSpecFromRole(ColorRole::Accent),
                         .border = colorSpecFromRole(ColorRole::OnAccent, 0.65F),
                         .borderWidth = 1.0F, .radius = radius, .width = width, .height = height});
    const float spread = i == 0 ? 0.0F : (i == 1 ? -1.0F : 1.0F);
    tile->setRotation(spread * 0.20F);
    tile->setPosition((side - width) * 0.5F + spread * side * 0.12F, side * (i == 0 ? 0.17F : 0.09F));
    auto fallback = ui::glyph({.glyph = "file", .glyphSize = side * 0.42F,
                               .color = colorSpecFromRole(ColorRole::OnAccent)});
    auto* glyph = fallback.get();
    tile->addChild(std::move(fallback));
    // The drag/pill scene is manually positioned. Arrange in the whole card
    // so the font baseline cannot put the glyph above the colored tile.
    glyph->arrange(renderer, LayoutRect{.width = width, .height = height});
    if (!previews[i].empty()) {
      auto image = ui::image({.fit = ImageFit::Cover, .radius = radius, .width = width, .height = height});
      auto* photo = image.get();
      tile->addChild(std::move(image));
      photo->setAsyncReadyCallback([photo, glyph] { glyph->setVisible(photo->loadState() != ImageLoad::Ready); });
      glyph->setVisible(photo->load(renderer, previews[i], {.targetSize = static_cast<int>(side), .mipmap = true})
                        != ImageLoad::Ready);
    }
    root->addChild(std::move(tile));
  }
  return root;
}
