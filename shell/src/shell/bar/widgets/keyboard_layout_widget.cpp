#include "shell/bar/widgets/keyboard_layout_widget.h"

#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "config/shadow_settings.h"
#include "dbus/tray/fcitx_status.h"
#include "dbus/tray/tray_service.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "shell/keyboard_layout_label.h"
#include "shell/panel/panel_manager.h"
#include "tokens/bar.h"
#include "tokens/menu.h"
#include "ui/builders.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "wayland/surface.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <linux/input-event-codes.h>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace {

  constexpr auto kRefreshTickInterval = std::chrono::milliseconds(40);
  constexpr int kRefreshBurstAttempts = 8;
  constexpr std::string_view kVerticalStableLabel = "WWW";
  constexpr std::int32_t kSettingsRow = -1;

} // namespace

KeyboardLayoutWidget::KeyboardLayoutWidget(
    wl_output* output, ConfigService& configService, CompositorPlatform& platform, RenderContext* renderContext,
    const TrayService* tray, std::string barPosition, Options options
)
    : m_output(output), m_configService(configService), m_platform(platform), m_renderContext(renderContext),
      m_tray(tray), m_displayMode(options.display), m_showGlyph(options.showGlyph), m_showLabel(options.showLabel),
      m_hideWhenSingleLayout(options.hideWhenSingleLayout), m_glyphName(std::move(options.glyph)),
      m_barPosition(std::move(barPosition)),
      m_customImage(widget_custom_image::fromConfig(options.customImage, options.customImageColorize)) {
  if (m_glyphName.empty()) {
    m_glyphName = "keyboard";
  }
}

KeyboardLayoutWidget::~KeyboardLayoutWidget() = default;

bool KeyboardLayoutWidget::onPointerEvent(const PointerEvent& event) {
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

void KeyboardLayoutWidget::create() {
  auto area = ui::inputArea({});
  m_area = area.get();
  // The list is a popup anchored to this widget, so left stays here; a `left` action in the config replaces it.
  area->setAcceptedButtons(InputArea::buttonMask(BTN_LEFT));
  area->setOnClick([this](const InputArea::PointerData& data) {
    if (!data.pressed && data.button == BTN_LEFT) {
      openLayoutMenu(data.serial == 0);
    }
  });

  if (m_customImage.enabled()) {
    area->addChild(ui::image({.out = &m_image, .fit = ImageFit::Contain}));
  } else {
    area->addChild(
        ui::glyph({
            .out = &m_glyph,
            .glyph = m_glyphName,
            .glyphSize = Tokens::componentBarIcon * m_contentScale,
            .color = widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)),
        })
    );
  }

  area->addChild(
      ui::label({
          .out = &m_label,
          .text = "--",
          .fontSize = Style::fontSizeBody * fontScale(),
          .fontWeight = labelFontWeight(),
          .fontFamily = labelFontFamily(),
      })
  );

  setRoot(std::move(area));

  // The bar's normal second tick refreshes passive compositor-side layout changes.
  // Click-initiated switches still use the short burst timer below for responsive feedback.
}

void KeyboardLayoutWidget::doLayout(Renderer& renderer, float containerWidth, float containerHeight) {
  if (m_label == nullptr || root() == nullptr) {
    return;
  }

  m_isVertical = containerHeight > containerWidth;
  sync(renderer);
  if (!root()->visible()) {
    root()->setSize(0.0F, 0.0F);
    return;
  }

  const bool showGlyph = m_showGlyph && (m_image != nullptr || m_glyph != nullptr);
  if (m_image != nullptr) {
    m_image->setVisible(m_showGlyph);
  }
  if (m_glyph != nullptr) {
    m_glyph->setVisible(m_showGlyph);
  }
  if (showGlyph) {
    if (m_image != nullptr) {
      widget_custom_image::sync(
          *m_image, renderer, m_customImage, m_contentScale, widgetIconColorOr(colorSpecFromRole(ColorRole::Label1))
      );
    } else {
      m_glyph->setGlyphSize(Tokens::componentBarIcon * m_contentScale);
      m_glyph->setColor(widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)));
      m_glyph->measure(renderer);
    }
    if (m_glyph != nullptr && m_glyph->width() <= 0.0F && m_glyphName == "keyboard") {
      // Some fonts may miss the keyboard glyph; use a guaranteed fallback.
      m_glyph->setGlyph("world");
      m_glyph->measure(renderer);
    }
  }

  m_label->setColor(widgetForegroundOr(colorSpecFromRole(ColorRole::Label1)));
  m_label->setVisible(m_showLabel);
  m_label->setTextAlign(m_isVertical ? TextAlign::Center : TextAlign::Start);
  if (m_showLabel) {
    const float stableLabelWidth = std::round(renderer
                                                  .measureText(
                                                      kVerticalStableLabel, m_label->fontSize(),
                                                      {labelFontWeight(), labelFontFamily()}, 0.0F, 0, TextAlign::Start
                                                  )
                                                  .width);
    m_label->setMinWidth(m_isVertical ? std::min(containerWidth, stableLabelWidth) : 0.0F);
    m_label->measure(renderer);
  }

  if (m_isVertical) {
    const float glyphW = showGlyph ? (m_image != nullptr ? m_image->width() : m_glyph->width()) : 0.0F;
    const float glyphH = showGlyph ? (m_image != nullptr ? m_image->height() : m_glyph->height()) : 0.0F;
    const float labelW = m_showLabel ? m_label->width() : 0.0F;
    const float labelH = m_showLabel ? m_label->height() : 0.0F;
    const float w = std::max(glyphW, labelW);
    float y = 0.0F;
    if (showGlyph) {
      if (m_image != nullptr) {
        m_image->setPosition(std::round((w - glyphW) * 0.5F), y);
      } else {
        m_glyph->setPosition(std::round((w - glyphW) * 0.5F), y);
      }
      y += glyphH;
    }
    if (m_showLabel) {
      m_label->setPosition(std::round((w - labelW) * 0.5F), y);
      y += labelH;
    }
    root()->setSize(w, y);
  } else {
    const float spacing = Style::spaceXs;
    float x = 0.0F;
    const float glyphH = showGlyph ? (m_image != nullptr ? m_image->height() : m_glyph->height()) : 0.0F;
    const float labelH = m_showLabel ? m_label->height() : 0.0F;
    const float h = std::max(glyphH, labelH);
    if (showGlyph) {
      if (m_image != nullptr) {
        const float imageY = std::round((h - m_image->height()) * 0.5F);
        m_image->setPosition(0.0F, imageY);
        x += m_image->width();
      } else {
        const float glyphY = std::round((h - m_glyph->height()) * 0.5F);
        m_glyph->setPosition(0.0F, glyphY);
        x += m_glyph->width();
      }
      if (m_showLabel) {
        x += spacing;
      }
    }
    if (m_showLabel) {
      const float labelY = std::round((h - m_label->height()) * 0.5F);
      m_label->setPosition(x, labelY);
      root()->setSize(m_label->x() + m_label->width(), h);
    } else {
      root()->setSize(x, h);
    }
  }
}

void KeyboardLayoutWidget::doUpdate(Renderer& renderer) { sync(renderer); }

std::optional<FcitxInputMethodState> KeyboardLayoutWidget::inputMethodState() const {
  if (m_tray == nullptr) {
    return std::nullopt;
  }
  return resolveFcitxInputMethodState(m_tray->items());
}

std::string KeyboardLayoutWidget::resolvedLayoutName() const {
  const auto state = m_platform.keyboardLayoutState();
  if (state.has_value() && state->currentIndex >= 0 && state->currentIndex < static_cast<int>(state->names.size())) {
    std::string actual = state->names[static_cast<std::size_t>(state->currentIndex)];
    if (!m_pendingLayoutName.empty() && (actual.empty() || actual == m_lastLayoutName)) {
      return m_pendingLayoutName;
    }
    return actual;
  }

  std::string layoutName = m_platform.currentKeyboardLayoutName();
  if (!m_pendingLayoutName.empty() && (layoutName.empty() || layoutName == m_lastLayoutName)) {
    return m_pendingLayoutName;
  }
  if (!layoutName.empty()) {
    return layoutName;
  }

  return m_pendingLayoutName;
}

void KeyboardLayoutWidget::sync(Renderer& renderer) {
  if (m_label == nullptr) {
    return;
  }

  const auto inputMethod = inputMethodState();
  bool visibilityChanged = false;

  if (auto* node = root(); node != nullptr) {
    // An active fcitx input method is its own source of layouts, so the compositor's count does not apply.
    const auto layoutNames = m_platform.keyboardLayoutNames();
    const bool shouldHide =
        m_hideWhenSingleLayout && !inputMethod.has_value() && !layoutNames.empty() && layoutNames.size() <= 1;
    const bool shown = !shouldHide;
    visibilityChanged = node->visible() != shown || node->participatesInLayout() != shown;
    node->setVisible(!shouldHide);
    node->setParticipatesInLayout(!shouldHide);
    if (shouldHide) {
      const bool geometryChanged = node->width() != 0.0F || node->height() != 0.0F;
      node->setSize(0.0F, 0.0F);
      if (visibilityChanged || geometryChanged) {
        requestRedraw();
      }
      return;
    }
  }

  std::string layoutName = inputMethod.has_value() ? inputMethod->label : resolvedLayoutName();
  if (!m_pendingLayoutName.empty() && layoutName == m_pendingLayoutName) {
    m_pendingLayoutName.clear();
    m_refreshAttemptsRemaining = 0;
    m_refreshTimer.stop();
  }
  std::string layoutLabel = inputMethod.has_value()
      ? resolveInputMethodLabel(layoutName, m_displayMode)
      : formatKeyboardLayoutLabel(layoutName, m_displayMode);
  if (m_isVertical) {
    layoutLabel = StringUtils::truncateUtf8CodePoints(layoutLabel, 3);
  }

  if (layoutName == m_lastLayoutName && layoutLabel == m_lastLabel && m_isVertical == m_lastVertical) {
    if (visibilityChanged) {
      requestRedraw();
    }
    return;
  }

  m_lastLayoutName = layoutName;
  m_lastLabel = layoutLabel;
  m_lastVertical = m_isVertical;

  if (m_image != nullptr) {
    m_image->setVisible(m_showGlyph);
  } else if (m_glyph != nullptr) {
    m_glyph->setVisible(m_showGlyph);
  }
  m_label->setVisible(m_showLabel);
  if (m_showLabel) {
    m_label->setFontSize((m_isVertical ? Style::fontSizeCaption : Style::fontSizeBody) * fontScale());
    m_label->setText(layoutLabel);
    m_label->setColor(widgetForegroundOr(colorSpecFromRole(ColorRole::Label1)));
    m_label->measure(renderer);
  }

  if (auto* area = static_cast<InputArea*>(root()); area != nullptr) {
    if (m_showLabel && layoutLabel == layoutName) {
      area->clearTooltip();
    } else {
      area->setTooltip(layoutName.empty() ? layoutLabel : layoutName);
    }
  }

  if (auto* node = root(); node != nullptr) {
    // Dim only when the click cannot switch: the compositor backend is missing and left is the list or the cycle.
    const auto* left = gestureBindings().find(noctalia::bar::Gesture::Left);
    const bool needsBackend = left == nullptr
        || (left->kind == noctalia::bar::WidgetAction::Kind::Ipc && left->verb == "keyboard-layout-cycle");
    node->setOpacity(needsBackend && !m_platform.hasKeyboardLayoutBackend() ? 0.85F : 1.0F);
  }

  requestRedraw();
}

// The compositor reports the new layout on its own schedule, so show the layout the cycle is
// about to land on and poll hard until reality catches up.
void KeyboardLayoutWidget::onGestureDispatch(
    noctalia::bar::Gesture gesture, const noctalia::bar::WidgetAction& action
) {
  (void)gesture;
  if (action.kind != noctalia::bar::WidgetAction::Kind::Ipc || action.verb != "keyboard-layout-cycle") {
    return;
  }

  const auto stateBefore = m_platform.keyboardLayoutState();
  if (stateBefore.has_value()
      && stateBefore->currentIndex >= 0
      && stateBefore->currentIndex < static_cast<int>(stateBefore->names.size())
      && stateBefore->names.size() > 1) {
    auto nextIndex = static_cast<std::size_t>(stateBefore->currentIndex + 1);
    if (nextIndex >= stateBefore->names.size()) {
      nextIndex = 0;
    }
    m_pendingLayoutName = stateBefore->names[nextIndex];
  }

  scheduleRefreshBurst();
  requestUpdate();
}

void KeyboardLayoutWidget::scheduleRefreshBurst() {
  m_refreshAttemptsRemaining = kRefreshBurstAttempts;
  armRefreshTick();
}

void KeyboardLayoutWidget::armRefreshTick() {
  m_refreshTimer.start(kRefreshTickInterval, [this] {
    if (m_refreshAttemptsRemaining <= 0) {
      m_pendingLayoutName.clear();
      m_refreshTimer.stop();
      requestUpdate();
      return;
    }

    --m_refreshAttemptsRemaining;
    if (m_refreshAttemptsRemaining > 0) {
      armRefreshTick();
    } else {
      m_pendingLayoutName.clear();
      m_refreshTimer.stop();
    }

    requestUpdate();
  });
}

void KeyboardLayoutWidget::openLayoutMenu(bool fromKeyboard) {
  // From the keyboard the bar holds the keys, and the pointer can be anywhere.
  Surface* surface = fromKeyboard ? m_platform.wayland().keyboardSurface() : m_platform.wayland().pointerSurface();
  if (m_renderContext == nullptr
      || m_area == nullptr
      || m_platform.layerSurfaceFor(WaylandSurface::wlOf(surface)) == nullptr) {
    return;
  }

  std::vector<ContextMenuControlEntry> entries;
  std::size_t current = ContextMenuControl::kNoHighlight;
  const auto state = m_platform.keyboardLayoutState();
  if (state.has_value()) {
    for (std::size_t i = 0; i < state->names.size(); ++i) {
      const bool active = static_cast<int>(i) == state->currentIndex;
      if (active && fromKeyboard) {
        current = i;
      }
      entries.push_back({
          .id = static_cast<std::int32_t>(i),
          .label = state->names[i],
          .checkmark = true,
          .toggleState = active ? 1 : 0,
      });
    }
    entries.push_back({.separator = true});
  }
  entries.push_back({.id = kSettingsRow, .label = i18n::tr("bar.widgets.keyboard-layout.settings")});

  if (m_menuPopup == nullptr) {
    m_menuPopup = std::make_unique<ContextMenuPopup>(m_platform.wayland(), *m_renderContext);
  }
  m_menuPopup->setShadowConfig(shadowSettings(m_configService.config()));
  m_menuPopup->setOnActivate([this](const ContextMenuControlEntry& entry) {
    if (entry.id == kSettingsRow) {
      PanelManager::instance().openSettingsWindow("keyboard", true);
    } else {
      selectLayout(entry.label);
    }
  });

  ContextMenuPopupRequest request{
      .entries = std::move(entries),
      .maxMenuWidth = Tokens::componentMenuMaxWidth * m_contentScale,
      .initialHighlight = current,
      .parent = PopupParent{.surface = surface, .output = m_platform.wayland().outputId(m_output)},
  };
  placeMenu(request, *m_area, m_barPosition);
  m_menuPopup->open(std::move(request));
}

void KeyboardLayoutWidget::selectLayout(const std::string& name) {
  if (m_platform.setKeyboardLayout(name)) {
    m_pendingLayoutName = name;
    scheduleRefreshBurst();
    requestUpdate();
  }
}
