#include "shell/bar/widgets/dock_more_popup.h"

#include "compositors/compositor_platform.h"
#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "config/shadow_settings.h"
#include "core/deferred_call.h"
#include "core/input/cursor_shape.h"
#include "core/ui_phase.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "tokens/badge.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/controls/count_badge.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/glass_surface.h"
#include "wayland/popup_surface.h"
#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <utility>

namespace {
  // A card of 8 around cells of 72 x 80: icon 40, 8 under it the name, 4 under that the dock's own mark.
  const float& kPad = Tokens::spaceP8;
  constexpr float kCellW = 72.0F;
  constexpr float kCellH = 80.0F;
  constexpr float kCellTop = 8.0F;
  constexpr float kIcon = 40.0F;
  const float& kNameGap = Tokens::spaceP8;
  const float& kNameInset = Tokens::spaceP4;
  constexpr float kMark = 2.0F;
  constexpr float kMarkOpen = 8.0F;
  constexpr float kMarkBottom = 3.0F;
  constexpr float kBadge = 16.0F;
  constexpr float kBadgeText = 10.0F;
  constexpr std::size_t kMaxColumns = 5;
} // namespace

DockMorePopup::DockMorePopup(CompositorPlatform& platform, ConfigService& config, RenderContext& renderContext)
    : m_platform(platform), m_config(config), m_renderContext(renderContext) {}

DockMorePopup::~DockMorePopup() {
  *m_alive = false;
  closeNow();
}

void DockMorePopup::defer(std::function<void()> fn) {
  DeferredCall::callLater([alive = std::weak_ptr<bool>(m_alive), fn = std::move(fn)] {
    if (const auto token = alive.lock(); token != nullptr && *token) {
      fn();
    }
  });
}

void DockMorePopup::open(Request request) {
  closeNow();
  if (request.parent == nullptr || request.apps.empty()) {
    return;
  }
  m_request = std::move(request);
  const std::size_t count = m_request.apps.size();
  m_columns = std::min(count, kMaxColumns);
  const std::size_t rows = (count + m_columns - 1) / m_columns;
  const float s = m_request.contentScale;
  m_chrome = popup_chrome::computeGeometry(
      std::round((2.0F * kPad + static_cast<float>(m_columns) * kCellW) * s),
      std::round((2.0F * kPad + static_cast<float>(rows) * kCellH) * s), shadowSettings(m_config.config()),
      Style::popupShadowsEnabled()
  );
  const auto place = ContextMenuPopup::edgePlacement(
      m_request.barPosition, static_cast<std::int32_t>(std::lround(Tokens::spaceChromeGap * s))
  );
  PopupSurfaceConfig config{
      .anchorX = m_request.anchor.x,
      .anchorY = m_request.anchor.y,
      .anchorWidth = std::max(1, m_request.anchor.width),
      .anchorHeight = std::max(1, m_request.anchor.height),
      .width = m_chrome.surfaceWidth,
      .height = m_chrome.surfaceHeight,
      .anchor = place.anchor,
      .gravity = place.gravity,
      .constraintAdjustment = place.constraintAdjustment,
      .offsetX = place.offsetX,
      .offsetY = place.offsetY,
      .serial = m_platform.lastInputSerial(),
      .grab = true,
  };
  popup_chrome::applyToConfig(config, m_chrome);

  m_scale = 0.92F;
  m_opacity = 0.0F;
  m_surface = std::make_unique<PopupSurface>(m_platform.wayland());
  m_surface->setOwner();
  m_surface->setRenderContext(&m_renderContext);
  m_surface->setAnimationManager(&m_animations);
  m_surface->setConfigureCallback([this](std::uint32_t, std::uint32_t) { m_surface->requestLayout(); });
  m_surface->setPrepareFrameCallback([this](bool, bool needsLayout) {
    if (m_surface == nullptr || m_surface->width() == 0 || m_surface->height() == 0) {
      return;
    }
    m_renderContext.makeCurrent(m_surface->renderTarget());
    if (m_sceneRoot == nullptr || (needsLayout && !m_closing)) {
      build();
    }
  });
  m_surface->setDismissedCallback([this] { defer([this] { closeNow(); }); });
  if (!m_surface->initialize(m_request.parent, m_request.output, config)) {
    m_surface.reset();
    return;
  }
  popup_chrome::setContentInputRegion(*m_surface, m_chrome);
  driveShown(true);
}

void DockMorePopup::close() {
  if (m_surface == nullptr || m_closing) {
    return;
  }
  m_surface->setInputRegion({});
  driveShown(false);
}

void DockMorePopup::closeNow() {
  m_animations.cancelAll();
  m_scaleAnim = m_opacityAnim = 0;
  m_closing = false;
  m_input.setSceneRoot(nullptr);
  m_lens = LensTrack{};
  m_cardGlass.reset();
  // The scene first: its images unload textures through the surface's renderer.
  m_sceneRoot.reset();
  m_surface.reset();
}

// Grow and Return (P10), as the window previews beside it.
void DockMorePopup::driveShown(bool shown) {
  m_closing = !shown;
  m_scaleAnim = m_animations.drive(
      m_scaleAnim, m_scale, shown ? 1.0F : 0.96F, Style::spring(shown ? Tokens::springOpen : Tokens::springClose),
      [this](float v) {
        m_scale = v;
        applyTransform();
      },
      [this] { m_scaleAnim = 0; }, nullptr, 0.0F, Unit::Scale, true
  );
  m_opacityAnim = m_animations.drive(
      m_opacityAnim, m_opacity, shown ? 1.0F : 0.0F, Style::spring(shown ? Tokens::springFade : Tokens::springFadeOut),
      [this](float v) {
        m_opacity = v;
        applyTransform();
      },
      [this] {
        m_opacityAnim = 0;
        if (m_closing) {
          // Never from inside the surface's own frame tick.
          defer([this] {
            if (m_closing) {
              closeNow();
            }
          });
        }
      }
  );
  applyTransform();
}

void DockMorePopup::applyTransform() {
  if (m_sceneRoot != nullptr) {
    m_sceneRoot->setScale(m_scale);
    m_sceneRoot->setOpacity(m_opacity);
  }
  if (m_surface != nullptr) {
    m_cardGlass.apply(m_scale, m_opacity);
    m_surface->requestRedraw();
  }
}

void DockMorePopup::build() {
  UiPhaseScope layoutPhase(UiPhase::Layout);
  Renderer& renderer = m_surface->renderTarget().renderer();
  const float s = m_request.contentScale;
  m_sceneRoot = ui::node({});
  m_glassConn = bindIslandTone(m_sceneRoot);
  m_sceneRoot->setSize(static_cast<float>(m_surface->width()), static_cast<float>(m_surface->height()));
  const float originX = m_chrome.contentX() + m_chrome.contentWidth * 0.5F;
  const float originY = m_request.barPosition == "top" ? m_chrome.contentY() : m_chrome.contentBottom();
  m_sceneRoot->setTransformOrigin(originX, originY);
  m_sceneRoot->setScale(m_scale);
  m_sceneRoot->setOpacity(m_opacity);
  popup_chrome::addShadow(
      *m_sceneRoot, m_surface.get(), m_chrome, shadowSettings(m_config.config()), Style::scaledMenuRadius(s)
  );
  Box* card = popup_chrome::addCardBackground(*m_sceneRoot, m_chrome, s, true);
  m_cardGlass.build(
      *m_surface, popup_chrome::menuCardShape(m_chrome, s, true), *card, *m_sceneRoot, originX, originY, m_scale, m_opacity
  );
  m_lens = LensTrack{};
  m_lens.setFlat(colorSpecFromRole(ColorRole::Lens));
  m_lens.attach(*m_sceneRoot, &m_animations, false, s);

  for (std::size_t i = 0; i < m_request.apps.size(); ++i) {
    const App& app = m_request.apps[i];
    const float x = std::round(m_chrome.contentX() + (kPad + static_cast<float>(i % m_columns) * kCellW) * s);
    const float y = std::round(m_chrome.contentY() + (kPad + static_cast<float>(i / m_columns) * kCellH) * s);
    const float w = std::round(kCellW * s);
    const float h = std::round(kCellH * s);
    const float icon = std::round(kIcon * s);
    const float iconX = std::round((w - icon) * 0.5F);
    const float iconY = std::round(kCellTop * s);

    InputArea* area = nullptr;
    m_sceneRoot->addChild(ui::inputArea({.out = &area, .x = x, .y = y, .width = w, .height = h}));
    area->accessibleState().name = app.name;
    area->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
    area->setOnEnter([this, x, y, w, h, s](const InputArea::PointerData&) {
      m_lens.moveTo(x, x + w, y, h, Style::scaledRadius(Tokens::radiusR12, s), true);
      m_surface->requestRedraw();
    });
    area->setOnLeave([this] {
      m_lens.fadeOut();
      if (m_surface != nullptr) {
        m_surface->requestRedraw();
      }
    });
    area->setOnClick([this, i](const InputArea::PointerData& data) {
      const bool menu = data.button == BTN_RIGHT;
      close();
      defer([press = m_request.onPress, i, menu] {
        if (press) {
          press(i, menu);
        }
      });
    });

    const auto add = [&](std::unique_ptr<Node> node, float left, float top) {
      node->setParticipatesInLayout(false);
      node->setHitTestVisible(false);
      node->setPosition(x + left, y + top);
      m_sceneRoot->addChild(std::move(node));
    };
    auto image = ui::image({.fit = ImageFit::Contain, .width = icon, .height = icon});
    if (!app.icon.path.empty()
        && image->load(renderer, app.icon.path, {.targetSize = static_cast<int>(icon), .mipmap = true}) != ImageLoad::Failed) {
      if (app.icon.symbolic) {
        image->setForegroundTint(colorSpecFromRole(ColorRole::Label1));
      }
      add(std::move(image), iconX, iconY);
    } else {
      auto glyph = ui::glyph({.glyph = "app-window", .glyphSize = icon, .color = colorSpecFromRole(ColorRole::Label1)});
      glyph->measure(renderer);
      add(std::move(glyph), iconX, iconY);
    }

    auto name = ui::label({
        .text = app.name,
        .fontSize = Style::fontSizeCaption * s,
        .fontWeight = app.active ? FontWeight::SemiBold : FontWeight::Medium,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxWidth = w - 2.0F * kNameInset * s,
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
    });
    name->measure(renderer);
    const float nameX = std::round((w - name->width()) * 0.5F);
    add(std::move(name), nameX, iconY + icon + std::round(kNameGap * s));

    if (app.open) {
      const float mark = std::round((app.here ? kMark : kMark + 1.0F) * s);
      const float length = app.here ? std::round(kMarkOpen * s) : mark;
      add(ui::box({
              .fill = colorSpecFromRole(app.here ? ColorRole::Label1 : ColorRole::Label2),
              .radius = mark * 0.5F,
              .width = length,
              .height = mark,
          }),
          std::round((w - length) * 0.5F), h - mark - std::round(kMarkBottom * s));
    }
    if (app.unread > 0) {
      Label* label = nullptr;
      auto badge = ui::box({.fill = colorSpecFromRole(ColorRole::Danger)});
      badge->addChild(ui::label({
          .out = &label,
          .fontSize = kBadgeText * s,
          .fontWeight = FontWeight::Bold,
          .color = fixedColorSpec(Color{.r = 1.0F, .g = 1.0F, .b = 1.0F}),
      }));
      const float height = std::round(kBadge * s);
      const float width = count_badge::layout(renderer, *badge, *label, app.unread, height, s);
      const float over = std::round(Tokens::componentBadgeOverhang * s);
      add(std::move(badge), iconX + icon + over - width, iconY - over);
    }
  }

  for (const auto& child : m_sceneRoot->children()) {
    child->layout(renderer);
  }
  m_input.setSceneRoot(m_sceneRoot.get());
  m_input.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_platform.setCursorShape(serial, std::to_underlying(shape));
  });
  m_surface->setSceneRoot(m_sceneRoot.get());
}

bool DockMorePopup::onPointerEvent(const PointerEvent& event) {
  if (!isOpen()) {
    return false;
  }
  const bool onPopup = event.surface != nullptr && event.surface == m_surface.get();
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  switch (event.type) {
  case PointerEvent::Type::Enter:
  case PointerEvent::Type::Motion:
    if (onPopup) {
      m_input.pointerMotion(x, y, event.serial);
    }
    return onPopup;
  case PointerEvent::Type::Leave:
    if (onPopup) {
      m_input.pointerLeave();
    }
    return false;
  case PointerEvent::Type::Button:
    if (onPopup) {
      m_input.pointerMotion(x, y, event.serial);
      m_input.pointerButton(x, y, event.button, event.pressed, event.serial, event.time, event.touch);
    }
    return onPopup;
  case PointerEvent::Type::Axis:
    return onPopup;
  }
  return false;
}
