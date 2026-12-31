#include "shell/bar/widgets/dock_trash_widget.h"

#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "render/scene/input_area.h"
#include "shell/dock_context_menu.h"
#include "dock/dock_trash.h"
#include "shell/panel/panel_manager.h"
#include "ui/builders.h"
#include "ui/controls/glyph.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/surface.h"
#include "wayland/wayland_seat.h"
#include "tokens/bar.h"

#include <linux/input-event-codes.h>
#include <utility>

DockTrashWidget::DockTrashWidget(
    CompositorPlatform& platform, ConfigService& config, RenderContext& renderContext, wl_output* output,
    const shell::dock::TrashAccess& trash, std::string barPosition, std::vector<std::string> showPath
)
    : m_platform(platform), m_config(config), m_renderContext(renderContext), m_output(output), m_trash(trash),
      m_barPosition(std::move(barPosition)), m_showPath(std::move(showPath)), m_full(trash.full) {}

DockTrashWidget::~DockTrashWidget() = default;

void DockTrashWidget::create() {
  auto area = ui::inputArea({});
  m_area = area.get();
  area->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
  area->setOnClick([this](const InputArea::PointerData& data) {
    if (data.button == BTN_LEFT && m_trash.open) {
      m_trash.open(m_output);
    } else if (data.button == BTN_RIGHT) {
      openMenu();
    }
  });
  area->addChild(ui::glyph({.out = &m_glyph, .glyph = "trash", .glyphSize = Tokens::componentBarIcon * m_contentScale}));
  setRoot(std::move(area));
  sync();
}

void DockTrashWidget::sync() {
  if (m_glyph == nullptr) {
    return;
  }
  if (m_glyph->setGlyph(m_full ? "trash-x" : "trash")) {
    m_glyph->markPaintDirty(); // as large as the one before it, so its layout alone paints nothing
  }
  m_glyph->setColor(
      m_dropHover ? colorSpecFromRole(ColorRole::Accent) : widgetIconColorOr(colorSpecFromRole(ColorRole::Label1))
  );
  m_area->setTooltip(i18n::tr(m_dropHover ? "desktop-icons.move-to-trash" : "dock.trash"));
  root()->setVisible(static_cast<bool>(m_trash.open));
}

void DockTrashWidget::setDropHover(bool hover) {
  if (std::exchange(m_dropHover, hover) != hover) {
    sync();
    requestRedraw();
  }
}

void DockTrashWidget::doLayout(Renderer& renderer, float /*containerWidth*/, float /*containerHeight*/) {
  if (m_glyph == nullptr || root() == nullptr) {
    return;
  }
  m_glyph->setGlyphSize(Tokens::componentBarIcon * m_contentScale);
  sync();
  m_glyph->measure(renderer);
  root()->setSize(m_glyph->width(), m_glyph->height());
}

void DockTrashWidget::doUpdate(Renderer& renderer) {
  if (std::exchange(m_full, m_trash.full) != m_trash.full || root()->visible() != static_cast<bool>(m_trash.open)) {
    sync();
    m_glyph->measure(renderer);
    requestRedraw();
  }
}

void DockTrashWidget::openMenu() {
  Surface* const surface = m_platform.wayland().pointerSurface();
  if (m_area == nullptr || m_platform.layerSurfaceFor(WaylandSurface::wlOf(surface)) == nullptr) {
    return;
  }
  const auto later = [this](std::function<void()> fn) {
    DeferredCall::callLater([alive = std::weak_ptr<void>(m_alive), fn = std::move(fn)] {
      if (!alive.expired()) {
        fn();
      }
    });
  };
  m_menu = shell::dock::createDockMenu(
      m_platform, m_config, m_renderContext, surface, m_output,
      {.anchor = popupAnchor(*m_area, m_barPosition), .edge = m_barPosition},
      {
          .openTrash = [this] { m_trash.open(m_output); },
          .hideTrash = [this, later] { later([this] { (void)m_config.setOverride(m_showPath, false); }); },
          .openSettings = [] { PanelManager::instance().openSettingsWindow("dock", true); },
          .closeMenu = [this, later] { later([this] { m_menu.reset(); }); },
      }
  );
}

bool DockTrashWidget::onPointerEvent(const PointerEvent& event) {
  if (m_menu == nullptr) {
    return false;
  }
  const bool consumed = shell::dock::routePopupEvent(*m_menu, event);
  if (!consumed && event.type == PointerEvent::Type::Button && event.pressed) {
    m_menu.reset();
    return true;
  }
  return consumed;
}
