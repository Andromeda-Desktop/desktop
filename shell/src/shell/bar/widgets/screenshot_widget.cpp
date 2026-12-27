#include "shell/bar/widgets/screenshot_widget.h"

#include "capture/screenshot_service.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "i18n/i18n.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/palette.h"
#include "ui/popup_return.h"
#include "ui/style.h"
#include "wayland/surface.h"
#include "wayland/wayland_seat.h"
#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <memory>

ScreenshotWidget::ScreenshotWidget(
    wl_output* output, ScreenshotService& screenshots, ConfigService& configService, CompositorPlatform& platform,
    RenderContext& renderContext, std::string barPosition, Options options
)
    : m_barGlyphId(std::move(options.glyph)), m_output(output), m_screenshots(screenshots),
      m_configService(configService), m_platform(platform), m_renderContext(renderContext),
      m_barPosition(std::move(barPosition)),
      m_customImage(widget_custom_image::fromConfig(options.customImage, options.customImageColorize)) {}

ScreenshotWidget::~ScreenshotWidget() = default;

bool ScreenshotWidget::onPointerEvent(const PointerEvent& event) {
  if (m_menuPopup == nullptr || !m_menuPopup->isOpen()) {
    return false;
  }
  const bool consumed = m_menuPopup->onPointerEvent(event);
  if (!consumed && event.type == PointerEvent::Type::Button && event.pressed) {
    m_menuPopup->close();
    return true;
  }
  return consumed;
}

void ScreenshotWidget::create() {
  auto area = ui::inputArea({});
  m_hitArea = area.get();
  // Left is a declared gesture action; right stays here because the capture menu is a popup
  // anchored to this widget.
  area->setAcceptedButtons(InputArea::buttonMask({BTN_RIGHT}));
  area->setOnClick([this](const InputArea::PointerData& data) {
    if (!data.pressed && data.button == BTN_RIGHT) {
      openCaptureMenu();
    }
  });

  if (m_customImage.enabled()) {
    area->addChild(ui::image({.out = &m_image, .fit = ImageFit::Contain}));
  } else {
    area->addChild(
        ui::glyph({
            .out = &m_glyph,
            .glyph = m_barGlyphId,
            .glyphSize = Tokens::componentBarIcon * m_contentScale,
            .color = widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)),
        })
    );
  }

  setRoot(std::move(area));
}

void ScreenshotWidget::doLayout(Renderer& renderer, float /*containerWidth*/, float /*containerHeight*/) {
  if (m_image != nullptr) {
    widget_custom_image::sync(
        *m_image, renderer, m_customImage, m_contentScale, widgetIconColorOr(colorSpecFromRole(ColorRole::Label1))
    );
    if (auto* node = root(); node != nullptr) {
      node->setSize(m_image->width(), m_image->height());
    }
    return;
  }
  if (m_glyph == nullptr) {
    return;
  }
  m_glyph->setGlyphSize(Tokens::componentBarIcon * m_contentScale);
  m_glyph->setColor(widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)));
  m_glyph->measure(renderer);
  if (auto* node = root(); node != nullptr) {
    node->setSize(m_glyph->width(), m_glyph->height());
  }
}

ScreenshotService::OutputOptions ScreenshotWidget::outputOptions() const {
  return ScreenshotService::outputOptionsFromConfig(m_configService.config());
}

void ScreenshotWidget::openCaptureMenu() {
  if (!m_screenshots.available()) {
    return;
  }

  std::vector<ContextMenuControlEntry> entries;
  entries.push_back(
      ContextMenuControlEntry{
          .id = 1,
          .label = i18n::tr("bar.screenshot.fullscreen"),
          .enabled = true,
      }
  );
  entries.push_back(
      ContextMenuControlEntry{
          .id = 2,
          .label = i18n::tr("bar.screenshot.region"),
          .enabled = true,
      }
  );

  Surface* pointerSurface = m_platform.wayland().pointerSurface();
  if (m_platform.layerSurfaceFor(WaylandSurface::wlOf(pointerSurface)) == nullptr || m_hitArea == nullptr) {
    return;
  }

  if (m_menuPopup == nullptr) {
    m_menuPopup = std::make_unique<ContextMenuPopup>(m_platform.wayland(), m_renderContext);
  }
  m_menuPopup->setShadowConfig(m_configService.config().shell.shadow);
  const auto options = outputOptions();
  m_menuPopup->setOnActivate([this, options, pointerSurface](const ContextMenuControlEntry& entry) {
    popup_return::endOver(pointerSurface); // the menu on its way out must not be in the picture
    if (entry.id == 1) {
      m_screenshots.captureFullscreenInteractive(m_renderContext, options);
      return;
    }
    if (entry.id == 2) {
      m_screenshots.beginRegionCapture(m_renderContext, options);
      return;
    }
  });

  constexpr float kMenuWidth = 246.0F;
  ContextMenuPopupRequest request{
      .entries = std::move(entries),
      .minMenuWidth = kMenuWidth * m_contentScale,
      .maxMenuWidth = Style::menuAutoMaxWidth * m_contentScale,
      .parent = PopupParent{.surface = pointerSurface, .output = m_platform.wayland().outputId(m_output)},
  };
  placeMenu(request, *m_hitArea, m_barPosition);
  m_menuPopup->open(std::move(request));
}
