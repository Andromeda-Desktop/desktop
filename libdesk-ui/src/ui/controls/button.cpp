#include "ui/controls/button.h"

#include "core/input/keybind_matcher.h"
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "render/scene/input_dispatcher.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "render/scene/accessible.h"

#include <cmath>
#include <memory>

namespace {

  Button::ButtonStateColors makeState(ColorSpec bg, ColorSpec border, ColorSpec label) {
    return Button::ButtonStateColors{
        .bg = bg,
        .border = border,
        .label = label,
    };
  }

  Button::ButtonStateColors selectedState() {
    return makeState(
        colorSpecFromRole(ColorRole::Accent), colorSpecFromRole(ColorRole::Accent),
        colorSpecFromRole(ColorRole::OnAccent)
    );
  }

  Button::ButtonPalette paletteForVariant(ButtonVariant variant) {
    constexpr float kDisabledAlpha = 0.55F;
    switch (variant) {
    case ButtonVariant::Default:
      return Button::ButtonPalette{
          .borderWidth = Style::borderWidth,
          .normal = makeState(
              colorSpecFromRole(ColorRole::Fill2), colorSpecFromRole(ColorRole::Stroke),
              colorSpecFromRole(ColorRole::Label1)
          ),
          .hover =
              makeState(colorSpecFromRole(ColorRole::Fill3), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)),
          .pressed = makeState(
              colorSpecFromRole(ColorRole::Accent), colorSpecFromRole(ColorRole::Accent),
              colorSpecFromRole(ColorRole::OnAccent)
          ),
          .disabled = makeState(
              colorSpecFromRole(ColorRole::Fill2, kDisabledAlpha),
              colorSpecFromRole(ColorRole::Stroke, Style::disabledOutlineAlpha),
              colorSpecFromRole(ColorRole::Label1, kDisabledAlpha)
          ),
          .selected = selectedState(),
      };
    case ButtonVariant::Primary:
      return Button::ButtonPalette{
          .borderWidth = 0.0F,
          .normal = makeState(
              colorSpecFromRole(ColorRole::Accent), clearColorSpec(), colorSpecFromRole(ColorRole::OnAccent)
          ),
          // Hover (and input focus, which draws as hover) washes the accent, never swaps it for grey (rulebook 6).
          .hover = makeState(
              colorSpecFromRole(ColorRole::Accent, 0.9F), clearColorSpec(), colorSpecFromRole(ColorRole::OnAccent)
          ),
          .pressed = makeState(
              colorSpecFromRole(ColorRole::Accent), clearColorSpec(), colorSpecFromRole(ColorRole::OnAccent)
          ),
          .disabled = makeState(
              colorSpecFromRole(ColorRole::Accent, kDisabledAlpha), clearColorSpec(),
              colorSpecFromRole(ColorRole::OnAccent)
          ),
          .selected = selectedState(),
      };
    case ButtonVariant::Secondary:
      return Button::ButtonPalette{
          .borderWidth = Style::borderWidth,
          .normal = makeState(
              colorSpecFromRole(ColorRole::Accent), colorSpecFromRole(ColorRole::Stroke),
              colorSpecFromRole(ColorRole::OnAccent)
          ),
          .hover =
              makeState(colorSpecFromRole(ColorRole::Fill3), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)),
          .pressed = makeState(
              colorSpecFromRole(ColorRole::Accent), colorSpecFromRole(ColorRole::Accent),
              colorSpecFromRole(ColorRole::OnAccent)
          ),
          .disabled = makeState(
              colorSpecFromRole(ColorRole::Accent, kDisabledAlpha),
              colorSpecFromRole(ColorRole::Stroke, Style::disabledOutlineAlpha),
              colorSpecFromRole(ColorRole::OnAccent)
          ),
          .selected = selectedState(),
      };
    case ButtonVariant::Destructive:
      return Button::ButtonPalette{
          .borderWidth = Style::borderWidth,
          .normal = makeState(
              colorSpecFromRole(ColorRole::Danger), colorSpecFromRole(ColorRole::Stroke),
              colorSpecFromRole(ColorRole::OnAccent)
          ),
          .hover = makeState(
              colorSpecFromRole(ColorRole::Danger, 0.9F), clearColorSpec(), colorSpecFromRole(ColorRole::OnAccent)
          ),
          .pressed = makeState(
              colorSpecFromRole(ColorRole::Danger), colorSpecFromRole(ColorRole::Danger),
              colorSpecFromRole(ColorRole::OnAccent)
          ),
          .disabled = makeState(
              colorSpecFromRole(ColorRole::Danger, kDisabledAlpha),
              colorSpecFromRole(ColorRole::Stroke, Style::disabledOutlineAlpha),
              colorSpecFromRole(ColorRole::OnAccent)
          ),
          .selected = selectedState(),
      };
    case ButtonVariant::Outline:
      return Button::ButtonPalette{
          .borderWidth = Style::borderWidth,
          .normal = makeState(
              colorSpecFromRole(ColorRole::SolidRegular), colorSpecFromRole(ColorRole::Stroke),
              colorSpecFromRole(ColorRole::Label1)
          ),
          .hover =
              makeState(colorSpecFromRole(ColorRole::Fill3), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)),
          .pressed = makeState(
              colorSpecFromRole(ColorRole::Accent), colorSpecFromRole(ColorRole::Accent),
              colorSpecFromRole(ColorRole::OnAccent)
          ),
          .disabled = makeState(
              colorSpecFromRole(ColorRole::SolidRegular, kDisabledAlpha),
              colorSpecFromRole(ColorRole::Stroke, Style::disabledOutlineAlpha),
              colorSpecFromRole(ColorRole::Label1, kDisabledAlpha)
          ),
          .selected = selectedState(),
      };
    case ButtonVariant::Ghost:
      return Button::ButtonPalette{
          .borderWidth = 0.0F,
          .normal = makeState(clearColorSpec(), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)),
          .hover =
              makeState(colorSpecFromRole(ColorRole::Fill3), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)),
          .pressed = makeState(
              colorSpecFromRole(ColorRole::Fill2), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)
          ),
          .disabled =
              makeState(clearColorSpec(), clearColorSpec(), colorSpecFromRole(ColorRole::Label1, kDisabledAlpha)),
          .selected = selectedState(),
      };
    case ButtonVariant::Tonal:
      return Button::ButtonPalette{
          .borderWidth = 0.0F,
          .normal =
              makeState(colorSpecFromRole(ColorRole::Fill3), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)),
          .hover = makeState(
              colorSpecFromRole(ColorRole::Label1, 0.16F), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)
          ),
          .pressed = makeState(
              colorSpecFromRole(ColorRole::Label1, 0.22F), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)
          ),
          .disabled = makeState(
              colorSpecFromRole(ColorRole::Fill3, kDisabledAlpha), clearColorSpec(),
              colorSpecFromRole(ColorRole::Label1, kDisabledAlpha)
          ),
          .selected = selectedState(),
      };
    case ButtonVariant::Tab:
      return Button::ButtonPalette{
          .borderWidth = 0.0F,
          .normal = makeState(clearColorSpec(), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)),
          .hover =
              makeState(colorSpecFromRole(ColorRole::Fill3), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)),
          .pressed = makeState(
              colorSpecFromRole(ColorRole::Fill2), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)
          ),
          .disabled = makeState(clearColorSpec(), clearColorSpec(), colorSpecFromRole(ColorRole::Label1)),
          .selected = std::nullopt,
      };
    case ButtonVariant::TabActive: {
      // The selected tab uses the Settings sidebar selection: an accent tint with label_1 content, never a solid fill.
      const ColorSpec tint = colorSpecFromRole(ColorRole::Accent, isResolvedLightTheme() ? 0.32F : 0.24F);
      const ColorSpec label = colorSpecFromRole(ColorRole::Label1);
      return Button::ButtonPalette{
          .borderWidth = 0.0F,
          .normal = makeState(tint, clearColorSpec(), label),
          .hover = makeState(tint, clearColorSpec(), label),
          .pressed = makeState(tint, clearColorSpec(), label),
          .disabled = makeState(colorSpecFromRole(ColorRole::Accent, kDisabledAlpha * 0.24F), clearColorSpec(), label),
          .selected = std::nullopt,
      };
    }
    }

    return {};
  }

} // namespace

Button::ButtonPalette Button::defaultPalette(ButtonVariant variant) { return paletteForVariant(variant); }

Button::Button() {
  setAccessible({.role = AccessibleRole::Button, .actionName = "press"});
  setAlign(FlexAlign::Center);
  setMinHeight(Style::controlHeight);
  setPadding(Style::spaceSm);
  setRadius(Style::scaledRadiusMd());

  auto area = std::make_unique<InputArea>();
  area->setOnEnter([this](const InputArea::PointerData& /*data*/) {
    applyVisualState();
    if (m_onEnter) {
      m_onEnter();
    }
  });
  area->setOnLeave([this] {
    applyVisualState();
    if (m_onLeave) {
      m_onLeave();
    }
  });
  area->setOnPress([this](const InputArea::PointerData& data) {
    applyVisualState();
    if (m_onPress) {
      m_onPress(data.localX, data.localY, data.pressed);
    }
  });
  area->setOnMotion([this](const InputArea::PointerData& data) {
    if (m_onMotion) {
      m_onMotion();
    }
    if (m_onPointerMotion) {
      m_onPointerMotion(data.localX, data.localY);
    }
  });
  area->setOnClick([this](const InputArea::PointerData& data) {
    if (!m_enabled) {
      return;
    }
    if (data.button == BTN_RIGHT && (m_onRightClick || m_onRightClickWithPointer)) {
      if (m_onRightClickWithPointer) {
        m_onRightClickWithPointer(data.sceneX, data.sceneY, data.serial, data.time);
      } else {
        m_onRightClick();
      }
    } else if (data.button == BTN_MIDDLE && m_onMiddleClick) {
      m_onMiddleClick();
    } else if (data.button == BTN_LEFT && m_onClick) {
      m_onClick();
    }
  });
  area->setFocusable(true);
  area->setOnFocusGain([this] {
    applyVisualState();
    if (m_onFocusChange) {
      m_onFocusChange(true);
    }
  });
  area->setOnFocusVisibleChange([this] { applyVisualState(); });
  area->setOnFocusLoss([this] {
    applyVisualState();
    if (m_onFocusChange) {
      m_onFocusChange(false);
    }
  });
  area->setOnKeyDown([this](const InputArea::KeyData& key) {
    if (!key.pressed || !m_enabled || !m_onClick) {
      return;
    }
    if (KeybindMatcher::matches(KeybindAction::Validate, key.sym, key.modifiers)) {
      m_onClick();
    }
  });
  area->setEnabled(false);
  m_inputArea = static_cast<InputArea*>(addChild(std::move(area)));
  m_inputArea->setParticipatesInLayout(false);
  m_inputArea->setZIndex(1);
  m_inputArea->setPosition(0.0F, 0.0F);
  m_inputArea->setFrameSize(width(), height());

  applyVariant();
  m_paletteConn = paletteChanged().connect([this] {
    // Re-derive color slots from the (possibly updated) palette and push
    // them immediately if no hover/press animation is in flight. Otherwise
    // the running animation keeps its old snapshot for one more tick and
    // the next applyVisualState() will resync.
    applyVariant();
  });
  m_buttonBordersConn =
      Style::buttonBordersChanged().connect([this] { setBorder(m_targetBorder, effectiveBorderWidth()); });
}

Button::~Button() {
  if (m_animId != 0 && animationManager() != nullptr) {
    animationManager()->cancel(m_animId);
    m_animId = 0;
  }
}

void Button::setText(std::string_view text) {
  // An icon-only button is named by its tooltip (kept in the description).
  auto& accessible = accessibleState();
  accessible.name = text.empty() ? accessible.description : std::string(text);
  // A glyph-only button must not grow the text-tier chrome (control height,
  // wider padding) just because its text was cleared: creating the label is
  // what flips the size tier, so skip it for empty text.
  if (text.empty() && m_label == nullptr) {
    return;
  }
  ensureLabel();
  m_label->setText(text);
  m_label->setVisible(!text.empty());
}

void Button::setGlyph(std::string_view name) {
  ensureGlyph();
  m_glyph->setGlyph(name);
}

void Button::setFontSize(float size) {
  ensureLabel();
  m_label->setFontSize(size);
  if (m_glyph != nullptr) {
    m_glyph->setGlyphSize(size);
  }
}

void Button::setGlyphSize(float size) {
  m_glyphSize = size;
  if (m_glyph != nullptr) {
    m_glyph->setGlyphSize(size);
  }
}

void Button::setGlyphColor(ColorSpec color) {
  m_glyphColor = color;
  applyColors(m_displayedBg, m_displayedBorder, m_displayedLabel);
}

void Button::setControlHeight(float height) {
  const float pinned = std::max(1.0F, height);
  setMinHeight(pinned);
  setMaxHeight(pinned);
}

void Button::setOnClick(std::function<void()> callback) {
  m_onClick = std::move(callback);
  refreshInputAreaEnabled();
}

void Button::setOnRightClick(std::function<void()> callback) {
  m_onRightClick = std::move(callback);
  refreshAcceptedButtons();
  refreshInputAreaEnabled();
}

void Button::setOnRightClickWithPointer(
    std::function<void(float sceneX, float sceneY, std::uint32_t serial, std::uint32_t time)> callback
) {
  m_onRightClickWithPointer = std::move(callback);
  refreshAcceptedButtons();
  refreshInputAreaEnabled();
}

void Button::setOnMiddleClick(std::function<void()> callback) {
  m_onMiddleClick = std::move(callback);
  refreshAcceptedButtons();
  refreshInputAreaEnabled();
}

void Button::refreshAcceptedButtons() {
  if (m_inputArea == nullptr) {
    return;
  }
  std::uint32_t mask = InputArea::buttonMask(BTN_LEFT);
  if (m_onRightClick || m_onRightClickWithPointer) {
    mask |= InputArea::buttonMask(BTN_RIGHT);
  }
  if (m_onMiddleClick) {
    mask |= InputArea::buttonMask(BTN_MIDDLE);
  }
  m_inputArea->setAcceptedButtons(mask);
}

void Button::setOnPress(std::function<void(float, float, bool)> callback) {
  m_onPress = std::move(callback);
  refreshInputAreaEnabled();
}

void Button::setOnMotion(std::function<void()> callback) {
  m_onMotion = std::move(callback);
  refreshInputAreaEnabled();
}

void Button::setOnPointerMotion(std::function<void(float, float)> callback) {
  m_onPointerMotion = std::move(callback);
  refreshInputAreaEnabled();
}

void Button::setOnEnter(std::function<void()> callback) {
  m_onEnter = std::move(callback);
  refreshInputAreaEnabled();
}

void Button::setOnLeave(std::function<void()> callback) {
  m_onLeave = std::move(callback);
  refreshInputAreaEnabled();
}

void Button::setHoverSuppressed(bool suppressed) {
  if (m_hoverSuppressed == suppressed) {
    return;
  }
  m_hoverSuppressed = suppressed;
  applyVisualState();
}

void Button::setHoverMix(float amount) {
  m_hoverMix = std::clamp(amount, 0.0F, 1.0F);
  applyColors(m_displayedBg, m_displayedBorder, m_displayedLabel);
}

void Button::setStateFillless(bool fillless) {
  if (m_statefillless == fillless) {
    return;
  }
  m_statefillless = fillless;
  applyVisualState();
}

void Button::setHoveredVisual(bool hovered) {
  if (m_hoveredVisual == hovered) {
    return;
  }
  m_hoveredVisual = hovered;
  applyVisualState();
}

void Button::setPressedVisual(bool pressed) {
  if (m_pressedVisual == pressed) {
    return;
  }
  m_pressedVisual = pressed;
  applyVisualState();
}

void Button::setCursorShape(CursorShape shape) {
  if (m_inputArea != nullptr) {
    m_inputArea->setCursorShape(shape);
  }
}

void Button::setBadge(std::string_view text) {
  ensureBadge();
  m_badgeLabel->setText(text);
  m_badge->setVisible(!text.empty());
}

void Button::setBadgeFontSize(float size) {
  ensureBadge();
  m_badgeLabel->setFontSize(size);
}

void Button::setTooltip(std::string_view text) {
  auto& accessible = accessibleState();
  if (accessible.name.empty() || accessible.name == accessible.description) {
    accessible.name = std::string(text);
  }
  accessible.description = std::string(text);
  if (m_inputArea == nullptr) {
    return;
  }
  if (text.empty()) {
    m_inputArea->clearTooltip();
  } else {
    m_inputArea->setTooltip(std::string(text));
  }
}

void Button::setTabStop(bool tabStop) {
  if (m_inputArea != nullptr) {
    m_inputArea->setTabStop(tabStop);
  }
}

void Button::setKeyboardFocusHint(bool hint) {
  if (m_keyboardFocusHint == hint) {
    return;
  }
  m_keyboardFocusHint = hint;
  applyVisualState();
}

void Button::setCheckBadge(bool shown, float scale, float radius, bool badge, const ColorSpec& ring) {
  m_checkBadgeScale = scale;
  if (m_checkBadge == nullptr) {
    if (!shown) {
      return;
    }
    auto badge = std::make_unique<Flex>();
    badge->setAlign(FlexAlign::Center);
    badge->setJustify(FlexJustify::Center);
    badge->setParticipatesInLayout(false);
    badge->setFill(colorSpecFromRole(ColorRole::Accent));
    auto check = std::make_unique<Glyph>();
    check->setGlyph("check");
    check->setColor(colorSpecFromRole(ColorRole::OnAccent));
    m_checkBadgeGlyph = static_cast<Glyph*>(badge->addChild(std::move(check)));
    m_checkBadge = static_cast<Flex*>(addChild(std::move(badge)));
  }
  constexpr float kBadgeSize = 20.0F;
  m_checkBadge->setRadius(kBadgeSize * 0.5F * scale);
  m_checkBadge->setSize(kBadgeSize * scale, kBadgeSize * scale);
  m_checkBadge->setMinWidth(kBadgeSize * scale);
  m_checkBadge->setMinHeight(kBadgeSize * scale);
  m_checkBadgeGlyph->setGlyphSize(Tokens::sizeSymbolInline * scale);
  m_checkBadge->setVisible(shown && badge);
  if (m_selectionRing == nullptr) {
    auto ring = std::make_unique<Flex>();
    ring->setParticipatesInLayout(false);
    m_selectionRing = static_cast<Flex*>(addChild(std::move(ring)));
  }
  m_selectionRing->setBorder(ring, Style::focusRingWidth * scale);
  m_selectionRingRadius = radius;
  m_selectionRing->setVisible(shown);
  m_checkBadge->setZIndex(1);
  markLayoutDirty();
}

void Button::ensureBadge() {
  if (m_badge != nullptr) {
    return;
  }
  auto badge = std::make_unique<Flex>();
  badge->setDirection(FlexDirection::Horizontal);
  badge->setAlign(FlexAlign::Center);
  badge->setJustify(FlexJustify::Center);
  badge->setPadding(2.0F, Style::spaceXs);
  badge->setRadius(Style::scaledRadiusSm());
  badge->setParticipatesInLayout(false);
  badge->setVisible(false);

  auto label = std::make_unique<Label>();
  label->setFontSize(Style::fontSizeCaption);
  m_badgeLabel = static_cast<Label*>(badge->addChild(std::move(label)));

  m_badge = static_cast<Flex*>(addChild(std::move(badge)));
  applyColors(m_targetBg, m_targetBorder, m_targetLabel);
}

void Button::updateInputArea() {
  if (m_inputArea != nullptr) {
    m_inputArea->setPosition(0.0F, 0.0F);
    m_inputArea->setFrameSize(width(), height());
  }
}

bool Button::hovered() const noexcept { return m_inputArea != nullptr && m_inputArea->hovered(); }

bool Button::pressed() const noexcept { return m_inputArea != nullptr && m_inputArea->pressed(); }

void Button::setEnabled(bool enabled) {
  accessibleState().disabled = !enabled;
  if (m_enabled == enabled) {
    return;
  }
  m_enabled = enabled;
  refreshInputAreaEnabled();
  applyVisualState();
}

void Button::setSelected(bool selected) {
  if (m_selected == selected) {
    return;
  }
  m_selected = selected;
  applyVisualState();
  markPaintDirty();
}

void Button::setContentAlign(ButtonContentAlign align) { m_contentAlign = align; }

void Button::setVariant(ButtonVariant variant) {
  if (m_variant == variant) {
    return;
  }
  m_variant = variant;
  m_customPalette.reset();
  applyVariant();
}

void Button::setCustomPalette(ButtonPalette customPalette) {
  m_customPalette = customPalette;
  applyVariant();
}

void Button::setSurfaceOpacity(float opacity) {
  const float clamped = std::clamp(opacity, 0.0F, 1.0F);
  if (m_surfaceOpacity == clamped) {
    return;
  }
  m_surfaceOpacity = clamped;
  applyVariant();
}

void Button::applyVariant() {
  m_palette = m_customPalette.value_or(paletteForVariant(m_variant));
  if (m_surfaceOpacity < 1.0F) {
    m_palette.normal.bg.alpha *= m_surfaceOpacity;
    m_palette.disabled.bg.alpha *= m_surfaceOpacity;
  }
  setBorder(m_palette.normal.border, effectiveBorderWidth());

  // Only seed targets before the first visual state application. Once the
  // button has been painted, applyVisualState() must compare against the
  // previous targets so variant/palette changes actually propagate.
  if (!m_visualStateInitialized) {
    m_targetBg = resolveColorSpec(m_palette.normal.bg, this);
    m_targetBorder = resolveColorSpec(m_palette.normal.border, this);
    m_targetLabel = resolveColorSpec(m_palette.normal.label, this);
  }
  applyVisualState();
}

void Button::refreshInputAreaEnabled() {
  if (m_inputArea != nullptr) {
    m_inputArea->setEnabled(
        m_enabled
        && (static_cast<bool>(m_onClick)
            || static_cast<bool>(m_onMotion)
            || static_cast<bool>(m_onPointerMotion)
            || static_cast<bool>(m_onPress)
            || static_cast<bool>(m_onEnter)
            || static_cast<bool>(m_onLeave)
            || static_cast<bool>(m_onRightClick)
            || static_cast<bool>(m_onRightClickWithPointer)
            || static_cast<bool>(m_onMiddleClick))
    );
  }
}

void Button::ensureLabel() {
  if (m_label != nullptr) {
    return;
  }
  auto label = std::make_unique<Label>();
  m_label = static_cast<Label*>(addChild(std::move(label)));
  setMinHeight(Style::controlHeight);
  setPadding(Style::spaceSm, Style::spaceMd);
  if (m_glyph != nullptr) {
    setDirection(FlexDirection::Horizontal);
    setGap(Style::spaceXs);
    placeGlyph();
  }
  applyColors(m_targetBg, m_targetBorder, m_targetLabel);
}

std::size_t Button::glyphIndex() const {
  const auto& kids = children();
  for (std::size_t i = 0; i < kids.size(); ++i) {
    if (kids[i].get() == m_label) {
      return m_glyphTrailing ? i + 1 : i;
    }
  }
  return kids.size();
}

void Button::setGlyphTrailing(bool trailing) {
  if (m_glyphTrailing == trailing) {
    return;
  }
  m_glyphTrailing = trailing;
  placeGlyph();
}

void Button::placeGlyph() {
  if (m_glyph == nullptr || m_label == nullptr) {
    return;
  }
  auto glyph = removeChild(m_glyph);
  m_glyph = static_cast<Glyph*>(insertChildAt(glyphIndex(), std::move(glyph)));
  markLayoutDirty();
}

void Button::ensureGlyph() {
  if (m_glyph != nullptr) {
    return;
  }
  // Flex places children in vector order: the glyph goes next to the label, on the side m_glyphTrailing names.
  if (m_label != nullptr) {
    auto glyph = std::make_unique<Glyph>();
    m_glyph = static_cast<Glyph*>(insertChildAt(glyphIndex(), std::move(glyph)));
  } else {
    auto glyph = std::make_unique<Glyph>();
    m_glyph = static_cast<Glyph*>(addChild(std::move(glyph)));
  }
  if (m_glyphSize) {
    m_glyph->setGlyphSize(*m_glyphSize);
  }
  if (m_label != nullptr) {
    setDirection(FlexDirection::Horizontal);
    setGap(Style::spaceXs);
  }
  applyColors(m_targetBg, m_targetBorder, m_targetLabel);
}

void Button::applyColors(const Color& bg, const Color& border, const Color& label) {
  m_displayedBg = bg;
  m_displayedBorder = border;
  m_displayedLabel = label;
  setFill(m_hoverMix > 0.0F ? lerpColor(bg, label, 0.08F * m_hoverMix) : bg);
  setBorder(border, effectiveBorderWidth());
  if (m_label != nullptr) {
    m_label->setColor(label);
  }
  if (m_glyph != nullptr) {
    m_glyph->setColor(m_glyphColor && m_enabled ? resolveColorSpec(*m_glyphColor, this) : label);
  }
  for (const auto& child : children()) {
    if (child.get() == m_label || child.get() == m_glyph || child.get() == m_badge || child.get() == m_checkBadge
        || child.get() == m_selectionRing) {
      continue;
    }
    if (auto* lbl = dynamic_cast<Label*>(child.get())) {
      lbl->setColor(label);
    } else if (auto* gl = dynamic_cast<Glyph*>(child.get())) {
      gl->setColor(label);
    }
  }
  if (m_badge != nullptr) {
    m_badge->setFill(Color{label.r, label.g, label.b, label.a * 0.85F});
    if (m_badgeLabel != nullptr) {
      m_badgeLabel->setColor(bg);
    }
  }
}

float Button::effectiveBorderWidth() const noexcept {
  return Style::buttonBordersEnabled() ? m_palette.borderWidth : 0.0F;
}

void Button::resolveVisualStateColors(Color& targetBg, Color& targetBorder, Color& targetLabel) const {
  const bool isKeyboardFocused = m_enabled && m_keyboardFocusHint;
  const bool isInputFocused = m_enabled && m_inputArea != nullptr && m_inputArea->focused();
  const bool keyboardNavFocus = isKeyboardFocused
      && (m_variant == ButtonVariant::TabActive
          || m_variant == ButtonVariant::Tab
          || m_variant == ButtonVariant::Ghost);
  bool isHovered = m_enabled && (m_hoveredVisual || (!m_hoverSuppressed && hovered()));
  if (isInputFocused && !keyboardNavFocus && !InputDispatcher::focusVisible()) {
    isHovered = true;
  }
  bool isPressed = m_enabled && (m_pressedVisual || pressed());
  bool isSelected = m_enabled && m_selected;

  if (!m_enabled) {
    targetBg = resolveColorSpec(m_palette.disabled.bg, this);
    targetBorder = resolveColorSpec(m_palette.disabled.border, this);
    targetLabel = resolveColorSpec(m_palette.disabled.label, this);
  } else if (isPressed) {
    targetBg = resolveColorSpec(m_palette.pressed.bg, this);
    targetBorder = resolveColorSpec(m_palette.pressed.border, this);
    targetLabel = resolveColorSpec(m_palette.pressed.label, this);
  } else if (isSelected && m_palette.selected.has_value()) {
    targetBg = resolveColorSpec(m_palette.selected->bg, this);
    targetBorder = resolveColorSpec(m_palette.selected->border, this);
    targetLabel = resolveColorSpec(m_palette.selected->label, this);
  } else if (keyboardNavFocus) {
    targetBg = resolveColorSpec(colorSpecFromRole(ColorRole::Accent), this);
    targetBorder = resolveColorSpec(clearColorSpec(), this);
    targetLabel = resolveColorSpec(colorSpecFromRole(ColorRole::OnAccent), this);
  } else if (isHovered || isSelected) {
    targetBg = resolveColorSpec(m_palette.hover.bg, this);
    targetBorder = resolveColorSpec(m_palette.hover.border, this);
    targetLabel = resolveColorSpec(m_palette.hover.label, this);
  } else {
    targetBg = resolveColorSpec(m_palette.normal.bg, this);
    targetBorder = resolveColorSpec(m_palette.normal.border, this);
    targetLabel = resolveColorSpec(m_palette.normal.label, this);
  }
  if (m_statefillless && m_enabled) {
    targetBg = resolveColorSpec(m_palette.normal.bg, this);
    targetBorder = resolveColorSpec(m_palette.normal.border, this);
  }
}

void Button::applyVisualState() {
  const bool ring = m_enabled && m_inputArea != nullptr && m_inputArea->focused() && InputDispatcher::focusVisible()
      && !(m_keyboardFocusHint
           && (m_variant == ButtonVariant::TabActive || m_variant == ButtonVariant::Tab
               || m_variant == ButtonVariant::Ghost));
  if (ring && m_focusRing == nullptr) {
    auto node = std::make_unique<Flex>();
    node->setParticipatesInLayout(false);
    node->setBorder(focusRingColorSpec(), Style::focusRingWidth);
    m_focusRing = static_cast<Flex*>(addChild(std::move(node)));
  }
  if (m_focusRing != nullptr && m_focusRing->visible() != ring) {
    m_focusRing->setVisible(ring);
    markLayoutDirty();
  }

  Color targetBg;
  Color targetBorder;
  Color targetLabel;
  resolveVisualStateColors(targetBg, targetBorder, targetLabel);

  if (!m_visualStateInitialized) {
    m_targetBg = targetBg;
    m_targetBorder = targetBorder;
    m_targetLabel = targetLabel;
    applyColors(targetBg, targetBorder, targetLabel);
    return;
  }

  if (targetBg == m_targetBg && targetBorder == m_targetBorder && targetLabel == m_targetLabel) {
    return;
  }

  if (animationManager() == nullptr) {
    applyColors(targetBg, targetBorder, targetLabel);
    m_targetBg = targetBg;
    m_targetBorder = targetBorder;
    m_targetLabel = targetLabel;
    return;
  }

  // Snapshot current display colors as the animation start point
  m_fromBg = m_displayedBg;
  m_fromBorder = m_displayedBorder;
  m_fromLabel = m_displayedLabel;
  m_targetBg = targetBg;
  m_targetBorder = targetBorder;
  m_targetLabel = targetLabel;

  if (m_animId != 0) {
    animationManager()->cancel(m_animId);
  }

  const bool toActive = m_hoveredVisual || m_pressedVisual;
  m_animId = animationManager()->animateSpring(
      0.0F, 1.0F, Style::spring(toActive ? Tokens::springFadeOut : Tokens::springFade),
      [this](float t) {
        applyColors(
            lerpColor(m_fromBg, m_targetBg, t), lerpColor(m_fromBorder, m_targetBorder, t),
            lerpColor(m_fromLabel, m_targetLabel, t)
        );
      },
      [this] { m_animId = 0; }
  );
  markPaintDirty();
}

void Button::applyLabelMaxWidth(bool honorAssignedBox) {
  if (m_label == nullptr) {
    return;
  }
  // Equal-width segmented buttons never call setMaxWidth, so their labels only learn their
  // budget from the box a parent assigned.
  float maxBtnWidth = maxWidth();
  if (honorAssignedBox && width() > 0.0F && (arrangingByLayout() || sizeAssignedByLayout())) {
    maxBtnWidth = maxBtnWidth > 0.0F ? std::min(maxBtnWidth, width()) : width();
  }
  if (maxBtnWidth <= 0.0F) {
    m_label->setMaxWidth(0.0F);
    return;
  }

  const float padding = paddingLeft() + paddingRight();
  // A glyph only eats into the label's width when it sits beside it; stacked above (vertical
  // buttons such as the control-center tiles) the label owns the full inner width.
  const bool glyphSharesRow = m_glyph != nullptr && m_glyph->visible() && direction() == FlexDirection::Horizontal;
  const float glyphW = glyphSharesRow ? m_glyph->width() + gap() : 0.0F;
  // Ceil: Label ceils its own box, so a cap derived back out of that box can land a fraction
  // under the text it already fits and ellipsize a label that does not overflow.
  m_label->setMaxWidth(std::ceil(std::max(0.0F, maxBtnWidth - padding - glyphW)));
  // A budget without a line limit wraps instead of ellipsizing: Pango only draws the ellipsis
  // once the content exceeds an explicit line budget.
  m_label->setMaxLines(1);
  m_label->setEllipsize(TextEllipsize::End);
}

void Button::doLayout(Renderer& renderer) {
  const bool useCurrentSize = arrangingByLayout() || !sizeAssignedByLayout();
  const float assignedWidth = useCurrentSize ? width() : 0.0F;
  const float assignedHeight = useCurrentSize ? height() : 0.0F;
  const bool hasVisibleLabel = m_label != nullptr && m_label->visible();
  const bool glyphOnly = m_glyph != nullptr && !hasVisibleLabel;

  // The label's budget subtracts the glyph's measured width, so the glyph measures first.
  if (m_glyph != nullptr) {
    m_glyph->measure(renderer);
  }
  if (m_label != nullptr) {
    applyLabelMaxWidth(/*honorAssignedBox=*/true);
    m_label->measure(renderer);
  }

  Flex::doLayout(renderer);

  // Buttons are often sized by a parent stretch pass. Preserve that assigned
  // box instead of collapsing back to intrinsic content width.
  if (assignedWidth > 0.0F || assignedHeight > 0.0F) {
    setSizeFromLayout(std::max(width(), assignedWidth), std::max(height(), assignedHeight));
  }

  if (glyphOnly && m_contentAlign == ButtonContentAlign::Center) {
    const bool hasAssignedWidth = assignedWidth > 0.0F;
    if (!hasAssignedWidth) {
      const float squareSize = std::max(width(), height());
      setSizeFromLayout(squareSize, squareSize);
    }
  }

  // The one primary action is a capsule; every other button keeps its rounded-rectangle radius (rulebook 9.5).
  if (m_variant == ButtonVariant::Primary && height() > 0.0F) {
    setRadius(height() * 0.5F);
  }

  // After Flex layout the content row is leading-anchored inside the padding.
  // Shift the whole group to honor m_contentAlign (Start leaves it as-is).
  if (m_contentAlign != ButtonContentAlign::Start) {
    float contentLeft = 0.0F;
    float contentRight = 0.0F;
    float contentTop = 0.0F;
    float contentBottom = 0.0F;
    bool haveContent = false;

    for (const auto& child : children()) {
      Node* node = child.get();
      if (node == nullptr || !node->visible() || !node->participatesInLayout() || node->zIndex() < 0) {
        continue;
      }
      const float left = node->x();
      const float right = node->x() + node->width();
      const float top = node->y();
      const float bottom = node->y() + node->height();
      if (!haveContent) {
        contentLeft = left;
        contentRight = right;
        contentTop = top;
        contentBottom = bottom;
        haveContent = true;
      } else {
        contentLeft = std::min(contentLeft, left);
        contentRight = std::max(contentRight, right);
        contentTop = std::min(contentTop, top);
        contentBottom = std::max(contentBottom, bottom);
      }
    }

    if (haveContent) {
      const float contentWidth = contentRight - contentLeft;
      const float contentHeight = contentBottom - contentTop;
      float targetLeft = 0.0F;
      if (m_contentAlign == ButtonContentAlign::Center) {
        targetLeft = (width() - contentWidth) * 0.5F;
      } else { // End
        targetLeft = std::round(Style::rtl() ? paddingLeft() : width() - contentWidth - paddingRight());
      }
      const float shiftX = targetLeft - contentLeft;
      const float targetTop = (height() - contentHeight) * 0.5F;
      const float shiftY = targetTop - contentTop;
      if (std::abs(shiftX) > 0.01F || std::abs(shiftY) > 0.01F) {
        for (const auto& child : children()) {
          Node* node = child.get();
          if (node == nullptr || !node->visible() || !node->participatesInLayout() || node->zIndex() < 0) {
            continue;
          }
          node->setPosition(node->x() + shiftX, node->y() + shiftY);
        }
      }
    }
  }

  if (m_inputArea != nullptr) {
    m_inputArea->setPosition(0.0F, 0.0F);
    m_inputArea->setSize(width(), height());
  }

  if (m_badge != nullptr && m_badge->visible()) {
    m_badgeLabel->measure(renderer);
    m_badge->setMinWidth(0.0F);
    m_badge->layout(renderer);
    m_badge->setMinWidth(m_badge->height());
    m_badge->layout(renderer);
    const float margin = Style::spaceXs;
    m_badge->setPosition(width() - m_badge->width() - margin, margin);
  }

  if (m_focusRing != nullptr && m_focusRing->visible()) {
    // Concentric outward: 2 px gap, then the 2 px ring (rulebook 11, R7); inset rings sit on the edge.
    const float out = m_focusRingInset ? 0.0F : Style::focusRingGap + Style::focusRingWidth;
    m_focusRing->setPosition(-out, -out);
    m_focusRing->setSize(width() + 2.0F * out, height() + 2.0F * out);
    m_focusRing->setRadius(radius() + out);
  }
  if (m_selectionRing != nullptr && m_selectionRing->visible()) {
    m_selectionRing->setPosition(0.0F, 0.0F);
    m_selectionRing->setSize(width(), height());
    m_selectionRing->setRadius(m_selectionRingRadius);
  }
  if (m_checkBadge != nullptr && m_checkBadge->visible()) {
    m_checkBadge->layout(renderer);
    const float inset = Style::spaceSm * m_checkBadgeScale;
    const float x = Style::rtl() ? inset : width() - m_checkBadge->width() - inset;
    m_checkBadge->setPosition(std::round(x), std::round(inset));
  }

  // Only apply visual state if no animation is in progress — a running
  // animation already owns the color transition and re-calling here would
  // reset its from/to snapshot, collapsing the animation to a no-op.
  if (m_animId == 0) {
    applyVisualState();
  }
  // Color changes before the first layout (the caller's initial variant and state) snap; later ones animate.
  m_visualStateInitialized = true;
}

LayoutSize Button::doMeasure(Renderer& renderer, const LayoutConstraints& constraints) {
  // Measuring reports intrinsic size; the assigned box is last pass's and would cap it.
  applyLabelMaxWidth(/*honorAssignedBox=*/false);
  return measureByLayout(renderer, constraints);
}

void Button::doArrange(Renderer& renderer, const LayoutRect& rect) { arrangeByLayout(renderer, rect); }

std::vector<std::vector<std::unique_ptr<Button>>>
wrapButtonsIntoRows(Renderer& renderer, std::vector<std::unique_ptr<Button>>& buttons, float maxWidth, float gap) {
  std::vector<std::vector<std::unique_ptr<Button>>> rows;
  if (buttons.empty()) {
    return rows;
  }

  std::vector<std::unique_ptr<Button>> currentRow;
  float currentRowWidth = 0.0F;

  for (auto& button : buttons) {
    if (!button) {
      continue;
    }
    const LayoutSize measured = button->measure(renderer, LayoutConstraints{});
    const float btnWidth = measured.width;

    if (!currentRow.empty() && currentRowWidth + gap + btnWidth > maxWidth) {
      rows.push_back(std::move(currentRow));
      currentRow.clear();
      currentRowWidth = 0.0F;
    }

    if (currentRow.empty()) {
      currentRowWidth = btnWidth;
    } else {
      currentRowWidth += gap + btnWidth;
    }
    currentRow.push_back(std::move(button));
  }

  if (!currentRow.empty()) {
    rows.push_back(std::move(currentRow));
  }

  buttons.clear();
  return rows;
}

void populateRowContainer(
    Flex& container, std::vector<std::vector<std::unique_ptr<Button>>> rows, float maxWidth, float gap
) {
  for (auto& rowButtons : rows) {
    auto row = std::make_unique<Flex>();
    row->setDirection(FlexDirection::Horizontal);
    row->setAlign(FlexAlign::Center);
    row->setGap(gap);
    row->setFillWidth(true);
    for (auto& btn : rowButtons) {
      if (rowButtons.size() == 1) {
        btn->setMaxWidth(maxWidth);
      } else {
        btn->setMaxWidth(0.0F);
      }
      btn->setFlexGrow(1.0F);
      row->addChild(std::move(btn));
    }
    container.addChild(std::move(row));
  }
}
