#include "shell/auth/auth_backdrop.h"

#include "platform/subsurface.h"
#include "protocols/glass_role.h"
#include "render/scene/node.h"
#include "ui/style.h"
#include "wayland/surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <utility>
#include <vector>

AuthBackdrop::AuthBackdrop() = default;
AuthBackdrop::~AuthBackdrop() = default;

void AuthBackdrop::sync(
    WaylandConnection& connection, WaylandSurface& front, Node& layer, std::source_location owner
) {
  const std::uint32_t width = front.width();
  const std::uint32_t height = front.height();
  if (width == 0 || height == 0) {
    return;
  }
  if (m_surface == nullptr) {
    if (m_refused || layer.parent() == nullptr || !front.supportsGlassRoles() || !connection.hasSubcompositor()) {
      return;
    }
    auto surface = connection.createSubsurface();
    surface->setDebugName("auth-backdrop");
    surface->setOwner(owner);
    surface->setRenderContext(front.renderContext());
    surface->skipFirstFrameHold();
    if (!surface->initialize(
            front, {.width = width, .height = height, .stacking = SubsurfaceStacking::BelowParent, .desynchronized = false}
        )) {
      m_refused = true;
      return;
    }
    surface->setInputRegion({});
    surface->setPresentedCallback([this, &front] {
      if (!m_presenting) {
        m_waits = true;
        front.requestRedraw();
      }
    });
    m_root = std::make_unique<Node>();
    m_root->addChild(layer.parent()->removeChild(&layer));
    surface->setSceneRoot(m_root.get());
    m_surface = std::move(surface);
  }
  m_root->setSize(static_cast<float>(width), static_cast<float>(height));
  m_surface->resize(width, height);
}

bool AuthBackdrop::takesGlass() const { return m_surface != nullptr && !Style::reduceTransparency(); }

bool AuthBackdrop::present(WaylandSurface& front, const Node* pill, std::span<const Card> cards) {
  if (m_surface == nullptr) {
    return false;
  }
  std::vector<GlassCard> glass;
  const auto add = [&glass](const Card& card) {
    float opacity = card.node->width() > 0.0F ? 1.0F : 0.0F;
    for (const Node* node = card.node; node != nullptr; node = node->parent()) {
      opacity *= node->visible() ? node->opacity() : 0.0F;
    }
    if (opacity <= 0.0F) {
      return;
    }
    float left = 0.0F;
    float top = 0.0F;
    float right = 0.0F;
    float bottom = 0.0F;
    Node::transformedBounds(card.node, left, top, right, bottom);
    const float scale = (right - left) / card.node->width();
    glass.push_back(
        {.rect = {left + card.part.x * scale, top + card.part.y * scale, card.part.w * scale, card.part.h * scale},
         .radius = card.radius * scale,
         .opacity = opacity,
         // White ink over any picture, as the lock's own.
         .role = glass::Role::Module}
    );
  };
  if (takesGlass()) {
    std::ranges::for_each(cards, add);
    if (pill != nullptr) {
      add({.node = pill, .part = {0.0F, 0.0F, pill->width(), pill->height()}, .radius = pill->height() * 0.5F});
    }
  }
  (void)front.setGlassCards(glass);
  // The whole screen fades as one.
  if (const Node* whole = front.sceneRoot(); whole != nullptr) {
    m_root->setOpacity(whole->opacity());
  }
  if (m_surface->redrawPending()) {
    m_presenting = true;
    m_surface->renderNow();
    m_presenting = false;
    m_waits = true;
  }
  return std::exchange(m_waits, false);
}
