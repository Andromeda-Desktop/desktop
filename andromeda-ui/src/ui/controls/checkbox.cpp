#include "ui/controls/checkbox.h"

#include "core/input/keybind_matcher.h"
#include "render/scene/input_area.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "render/scene/accessible.h"
#include "tokens/check.h"

#include <algorithm>
#include <cmath>
#include <memory>

Checkbox::Checkbox() {
  setAccessible({.role = AccessibleRole::CheckBox, .checked = false, .actionName = "toggle"});
  m_box = static_cast<Box*>(addChild(std::make_unique<Box>()));
  // The checked look lies over the empty box, so the two cross on one opacity.
  m_checkedBox = static_cast<Box*>(addChild(std::make_unique<Box>()));

  auto checkGlyph = std::make_unique<Glyph>();
  checkGlyph->setGlyph("check");
  m_checkGlyph = static_cast<Glyph*>(addChild(std::move(checkGlyph)));

  auto area = std::make_unique<InputArea>();
  area->setFocusable(true);
  area->setOnEnter([this](const InputArea::PointerData& /*data*/) { applyState(); });
  area->setOnLeave([this] { applyState(); });
  area->setOnPress([this](const InputArea::PointerData& /*data*/) { applyState(); });
  area->setOnFocusGain([this] { syncFocusRing(); });
  area->setOnFocusLoss([this] { syncFocusRing(); });
  area->setOnFocusVisibleChange([this] { syncFocusRing(); });
  area->setOnKeyDown([this](const InputArea::KeyData& key) {
    if (key.pressed && KeybindMatcher::matches(KeybindAction::Validate, key.sym, key.modifiers)) {
      toggleFromInput();
    }
  });
  area->setOnClick([this](const InputArea::PointerData& /*data*/) { toggleFromInput(); });
  m_inputArea = static_cast<InputArea*>(addChild(std::move(area)));

  applyState();
  applyMark();
}

void Checkbox::toggleFromInput() {
  if (!m_enabled) {
    return;
  }
  const bool next = !m_checked;
  setChecked(next);
  if (m_onChange) {
    m_onChange(next);
  }
}

void Checkbox::setChecked(bool checked) {
  accessibleState().checked = checked;
  if (m_checked == checked) {
    return;
  }
  m_checked = checked;
  m_mark.set(*this, checked, [this] { applyMark(); });
}

void Checkbox::setEnabled(bool enabled) {
  accessibleState().disabled = !enabled;
  if (m_enabled == enabled) {
    return;
  }
  m_enabled = enabled;
  if (m_inputArea != nullptr) {
    m_inputArea->setEnabled(enabled);
  }
  applyState();
  syncFocusRing();
}

void Checkbox::setOnChange(std::function<void(bool)> callback) { m_onChange = std::move(callback); }

void Checkbox::setScale(float scale) {
  m_scale = std::max(0.1F, scale);
  applyState();
  markLayoutDirty();
}

void Checkbox::setCheckedColors(
    std::optional<ColorSpec> fill, std::optional<ColorSpec> border, std::optional<ColorSpec> glyph
) {
  m_checkedFill = fill;
  m_checkedBorder = border;
  m_checkedGlyph = glyph;
  applyState();
}

bool Checkbox::hovered() const noexcept { return m_inputArea != nullptr && m_inputArea->hovered(); }

bool Checkbox::pressed() const noexcept { return m_inputArea != nullptr && m_inputArea->pressed(); }

void Checkbox::doLayout(Renderer& renderer) {
  const float touchSize = Style::controlHeight * m_scale;
  const float boxSize = Tokens::componentCheckSize * m_scale;
  const float boxInset = (touchSize - boxSize) * 0.5F;

  setSize(touchSize, touchSize);

  for (Box* box : {m_box, m_checkedBox}) {
    box->setPosition(boxInset, boxInset);
    box->setFrameSize(boxSize, boxSize);
    box->setRadius(Style::scaledRadius(Tokens::componentCheckRadius, m_scale));
  }

  m_checkGlyph->setGlyphSize(Tokens::sizeSymbolInline * m_scale);
  m_checkGlyph->measure(renderer);
  m_checkGlyph->setPosition(
      std::round(boxInset + (boxSize - m_checkGlyph->width()) * 0.5F),
      std::round(boxInset + (boxSize - m_checkGlyph->height()) * 0.5F)
  );

  m_inputArea->setPosition(0.0F, 0.0F);
  m_inputArea->setFrameSize(width(), height());
  syncFocusRing();
}

void Checkbox::applyState() {
  const float borderWidth = Style::borderWidth * m_scale;
  m_box->setFill(colorSpecFromRole(m_enabled && hovered() ? ColorRole::Fill1 : ColorRole::SolidRegular));
  m_box->setBorder(colorSpecFromRole(ColorRole::Label3), borderWidth);
  m_checkedBox->setFill(m_checkedFill.value_or(colorSpecFromRole(ColorRole::Accent)));
  m_checkedBox->setBorder(m_checkedBorder.value_or(colorSpecFromRole(ColorRole::Accent)), borderWidth);
  m_checkGlyph->setColor(m_checkedGlyph.value_or(colorSpecFromRole(ColorRole::OnAccent)));
  setOpacity(Style::enabledOpacity(m_enabled));
}

void Checkbox::applyMark() {
  const float opacity = m_mark.opacity();
  m_box->setVisible(opacity < 1.0F);
  m_checkedBox->setVisible(opacity > 0.0F);
  m_checkedBox->setOpacity(opacity);
  m_checkGlyph->setVisible(opacity > 0.0F);
  m_checkGlyph->setOpacity(opacity);
  m_checkGlyph->setScale(m_mark.scale());
}

void Checkbox::syncFocusRing() {
  m_focusRing.sync(
      *this, m_enabled && FocusRing::wanted(m_inputArea),
      {.x = m_box->x(), .y = m_box->y(), .width = m_box->width(), .height = m_box->height(),
       .radius = Style::scaledRadius(Tokens::componentCheckRadius, m_scale)}
  );
}
