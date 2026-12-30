#include "ui/controls/radio_button.h"

#include "core/input/keybind_matcher.h"
#include "render/scene/input_area.h"
#include "ui/controls/box.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "render/scene/accessible.h"
#include "tokens/check.h"

#include <algorithm>
#include <memory>

RadioButton::RadioButton() {
  setAccessible({.role = AccessibleRole::RadioButton, .checked = false, .actionName = "select"});
  m_outer = static_cast<Box*>(addChild(std::make_unique<Box>()));
  // The checked look lies over the empty circle, so the two cross on one opacity.
  m_checkedOuter = static_cast<Box*>(addChild(std::make_unique<Box>()));
  m_dot = static_cast<Box*>(addChild(std::make_unique<Box>()));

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
      selectFromInput();
    }
  });
  area->setOnClick([this](const InputArea::PointerData& /*data*/) { selectFromInput(); });
  m_inputArea = static_cast<InputArea*>(addChild(std::move(area)));

  applyState();
  applyMark();
}

void RadioButton::selectFromInput() {
  if (!m_enabled || m_checked) {
    return;
  }
  setChecked(true);
  if (m_onChange) {
    m_onChange(true);
  }
}

void RadioButton::setChecked(bool checked) {
  accessibleState().checked = checked;
  if (m_checked == checked) {
    return;
  }
  m_checked = checked;
  m_mark.set(*this, checked, [this] { applyMark(); });
}

void RadioButton::setEnabled(bool enabled) {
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

void RadioButton::setOnChange(std::function<void(bool)> callback) { m_onChange = std::move(callback); }

void RadioButton::setScale(float scale) {
  m_scale = std::max(0.1F, scale);
  applyState();
  markLayoutDirty();
}

bool RadioButton::hovered() const noexcept { return m_inputArea != nullptr && m_inputArea->hovered(); }

bool RadioButton::pressed() const noexcept { return m_inputArea != nullptr && m_inputArea->pressed(); }

void RadioButton::doLayout(Renderer& /*renderer*/) {
  const float touchSize = Style::controlHeight * m_scale;
  const float circle = Tokens::componentCheckSize * m_scale;
  const float dot = Tokens::componentCheckRadioDot * m_scale;

  setSize(touchSize, touchSize);

  const auto place = [touchSize](Box& box, float size) {
    box.setPosition((touchSize - size) * 0.5F, (touchSize - size) * 0.5F);
    box.setFrameSize(size, size);
    box.setRadius(size * 0.5F);
  };
  place(*m_outer, circle);
  place(*m_checkedOuter, circle);
  place(*m_dot, dot);

  m_inputArea->setPosition(0.0F, 0.0F);
  m_inputArea->setFrameSize(width(), height());
  syncFocusRing();
}

void RadioButton::applyState() {
  const float borderWidth = Style::borderWidth * m_scale;
  m_outer->setFill(colorSpecFromRole(m_enabled && hovered() ? ColorRole::Fill1 : ColorRole::SolidRegular));
  m_outer->setBorder(colorSpecFromRole(ColorRole::Label3), borderWidth);
  m_checkedOuter->setFill(colorSpecFromRole(ColorRole::Accent));
  m_dot->setFill(colorSpecFromRole(ColorRole::OnAccent));
  setOpacity(Style::enabledOpacity(m_enabled));
}

void RadioButton::applyMark() {
  const float opacity = m_mark.opacity();
  m_outer->setVisible(opacity < 1.0F);
  m_checkedOuter->setVisible(opacity > 0.0F);
  m_checkedOuter->setOpacity(opacity);
  m_dot->setVisible(opacity > 0.0F);
  m_dot->setOpacity(opacity);
  m_dot->setScale(m_mark.scale());
}

void RadioButton::syncFocusRing() {
  m_focusRing.sync(
      *this, m_enabled && FocusRing::wanted(m_inputArea),
      {.x = m_outer->x(), .y = m_outer->y(), .width = m_outer->width(), .height = m_outer->height(),
       .radius = m_outer->width() * 0.5F}
  );
}
