#include "ui/controls/toggle.h"

#include "core/input/keybind_matcher.h"
#include "render/animation/animation_manager.h"
#include "render/core/color.h"
#include "render/core/render_styles.h"
#include "render/scene/input_area.h"
#include "render/scene/rect_node.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "render/scene/accessible.h"
#include "tokens/toggle.h"

#include <algorithm>
#include <memory>

Toggle::Toggle() {
  setAccessible({.role = AccessibleRole::ToggleButton, .checked = false, .actionName = "toggle"});
  setAlign(FlexAlign::Center);
  setDirection(FlexDirection::Horizontal);
  setMirrorInRtl(false);
  setBorder(colorSpecFromRole(ColorRole::Stroke), Style::borderWidth);

  m_thumbShadow = static_cast<RectNode*>(addChild(std::make_unique<RectNode>()));
  m_thumbShadow->setParticipatesInLayout(false);
  auto thumb = std::make_unique<RectNode>();
  m_thumb = static_cast<RectNode*>(addChild(std::move(thumb)));
  m_thumb->setParticipatesInLayout(false);

  auto area = std::make_unique<InputArea>();
  area->setOnEnter([this](const InputArea::PointerData& /*data*/) { applyState(); });
  area->setOnLeave([this] {
    updatePressWiden();
    applyState();
  });
  area->setOnPress([this](const InputArea::PointerData& /*data*/) {
    updatePressWiden();
    applyState();
  });
  area->setOnCancel([this] { updatePressWiden(); });
  area->setOnClick([this](const InputArea::PointerData& /*data*/) {
    if (!m_enabled) {
      return;
    }
    activateFromInput();
  });
  area->setFocusable(true);
  area->setOnFocusGain([this] { syncFocusRing(); });
  area->setOnFocusLoss([this] { syncFocusRing(); });
  area->setOnFocusVisibleChange([this] { syncFocusRing(); });
  area->setOnKeyDown([this](const InputArea::KeyData& key) {
    if (!key.pressed || !m_enabled) {
      return;
    }
    if (KeybindMatcher::matches(KeybindAction::Validate, key.sym, key.modifiers)) {
      activateFromInput();
    }
  });
  m_inputArea = static_cast<InputArea*>(addChild(std::move(area)));
  m_inputArea->setParticipatesInLayout(false);
  m_inputArea->setZIndex(1);

  applySize();
  applyState();
  m_paletteConn = paletteChanged().connect([this] { applyAnimatedState(m_animationProgress); });
}

void Toggle::setChecked(bool checked) {
  accessibleState().checked = checked;
  if (m_checked == checked) {
    return;
  }
  m_checked = checked;

  if (animationManager() != nullptr) {
    travel(0.0F, 0.0F);
  } else {
    applyState();
  }
}

void Toggle::travel(float knobVelocity, float colorVelocity) {
  const float target = m_checked ? 1.0F : 0.0F;
  m_animId = animationManager()->drive(
      m_animId, m_animationProgress, target, Style::spring(Tokens::springSnap),
      [this](float t) { applyAnimatedState(t); }, [this] { m_animId = 0; }, this, knobVelocity, Unit::Scale, true
  );
  // P4: the track colour runs on fade, apart from the knob's snap travel.
  m_colorAnimId = animationManager()->drive(
      m_colorAnimId, m_colorProgress, target, Style::spring(Tokens::springFade),
      [this](float t) {
        m_colorProgress = t;
        applyAnimatedState(m_animationProgress);
      },
      [this] { m_colorAnimId = 0; }, this, colorVelocity, Unit::Progress, true
  );
  // Mark dirty so the surface's frame loop restarts and ticks the animation
  markPaintDirty();
}

Toggle::Motion Toggle::motion() const {
  const AnimationManager* animations = animationManager();
  return {
      .knob = m_animationProgress,
      .knobVelocity = animations != nullptr ? animations->velocity(m_animId) : 0.0F,
      .color = m_colorProgress,
      .colorVelocity = animations != nullptr ? animations->velocity(m_colorAnimId) : 0.0F,
  };
}

void Toggle::continueFrom(const Motion& motion) {
  const float target = m_checked ? 1.0F : 0.0F;
  if (animationManager() == nullptr || (motion.knob == target && motion.color == target)) {
    return;
  }
  m_colorProgress = motion.color;
  applyAnimatedState(motion.knob);
  travel(motion.knobVelocity, motion.colorVelocity);
}

void Toggle::setCheckedImmediate(bool checked) {
  accessibleState().checked = checked;
  if (m_checked == checked) {
    return;
  }
  m_checked = checked;
  if (m_animId != 0 && animationManager() != nullptr) {
    animationManager()->cancel(m_animId);
    m_animId = 0;
  }
  if (m_colorAnimId != 0 && animationManager() != nullptr) {
    animationManager()->cancel(m_colorAnimId);
    m_colorAnimId = 0;
  }
  applyState();
}

void Toggle::setEnabled(bool enabled) {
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

void Toggle::setToggleSize(ToggleSize size) {
  if (m_size == size) {
    return;
  }
  m_size = size;
  applySize();
  applyState();
}

void Toggle::setScale(float scale) {
  m_scale = std::max(0.1F, scale);
  applySize();
  applyState();
  markLayoutDirty();
}

void Toggle::setColors(const Colors& colors) {
  m_colors = colors;
  applyAnimatedState(m_animationProgress);
  markPaintDirty();
}

void Toggle::setOnChange(std::function<void(bool)> callback) { m_onChange = std::move(callback); }

void Toggle::setTabFocusKey(std::string key) {
  if (m_inputArea != nullptr) {
    m_inputArea->setTabFocusKey(std::move(key));
  }
}

void Toggle::activateFromInput() {
  const bool next = !m_checked;
  setChecked(next);
  if (m_onChange) {
    m_onChange(next);
  }
}

void Toggle::activate() {
  if (m_enabled) {
    activateFromInput();
  }
}

bool Toggle::hovered() const noexcept { return m_inputArea != nullptr && m_inputArea->hovered(); }

bool Toggle::pressed() const noexcept { return m_inputArea != nullptr && m_inputArea->pressed(); }

void Toggle::doLayout(Renderer& renderer) {
  Flex::doLayout(renderer);

  if (m_inputArea != nullptr) {
    m_inputArea->setPosition(0.0F, 0.0F);
    m_inputArea->setFrameSize(width(), height());
  }
  syncFocusRing();
}

void Toggle::syncFocusRing() {
  m_focusRing.sync(
      *this, m_enabled && FocusRing::wanted(m_inputArea), {.width = width(), .height = height(), .radius = radius()}
  );
}

LayoutSize Toggle::doMeasure(Renderer& renderer, const LayoutConstraints& constraints) {
  return measureByLayout(renderer, constraints);
}

void Toggle::doArrange(Renderer& renderer, const LayoutRect& rect) { arrangeByLayout(renderer, rect); }

void Toggle::applySize() {
  switch (m_size) {
  case ToggleSize::Small:
    m_thumbSize = Style::toggleThumbSizeSm * m_scale;
    m_inset = Style::toggleInsetSm * m_scale;
    m_travel = Style::toggleTravelSm * m_scale;
    break;
  case ToggleSize::Medium:
    m_thumbSize = Style::toggleThumbSizeMd * m_scale;
    m_inset = Style::toggleInsetMd * m_scale;
    m_travel = Style::toggleTravelMd * m_scale;
    break;
  case ToggleSize::Large:
    m_thumbSize = Style::toggleThumbSizeLg * m_scale;
    m_inset = Style::toggleInsetLg * m_scale;
    m_travel = Style::toggleTravelLg * m_scale;
    break;
  }

  m_thumb->setFrameSize(m_thumbSize, m_thumbSize);
  // The thumb is placed by hand, so the padding alone gives the track size.
  setPadding(m_inset, m_inset + m_travel + m_thumbSize, m_inset + m_thumbSize, m_inset);
  setRadius((m_thumbSize + (m_inset * 2.0F)) * 0.5F);
}

void Toggle::applyState() {
  if (m_animId == 0 && m_colorAnimId == 0) {
    m_colorProgress = m_checked ? 1.0F : 0.0F;
    applyAnimatedState(m_checked ? 1.0F : 0.0F);
  } else {
    applyAnimatedState(m_animationProgress);
  }
}

// P4: while pressed the knob widens toward its travel side, on snap.
void Toggle::updatePressWiden() {
  const float target = m_enabled && pressed() ? 1.0F : 0.0F;
  if (animationManager() == nullptr) {
    m_widen = target;
    applyAnimatedState(m_animationProgress);
    return;
  }
  m_widenAnimId = animationManager()->drive(
      m_widenAnimId, m_widen, target, Style::spring(Tokens::springSnap),
      [this](float w) {
        m_widen = w;
        applyAnimatedState(m_animationProgress);
      },
      [this] { m_widenAnimId = 0; }, this, 0.0F, Unit::Progress, true
  );
  markPaintDirty();
}

void Toggle::applyAnimatedState(float t) {
  m_animationProgress = t;
  const float mixT = std::clamp(m_colorProgress, 0.0F, 1.0F);
  const Colors colors = m_colors.value_or(Colors{.trackOff = ColorRole::Fill2, .trackOn = ColorRole::Accent,
                                                 .thumbOff = ColorRole::OnAccent, .thumbOn = ColorRole::OnAccent});
  const Color trackColor = lerpColor(colorForRole(colors.trackOff, this), colorForRole(colors.trackOn, this), mixT);
  const Color thumbColor = lerpColor(colorForRole(colors.thumbOff, this), colorForRole(colors.thumbOn, this), mixT);
  const float along = Style::rtl() ? 1.0F - t : t;
  const float extra = Tokens::componentTogglePressWiden * m_scale * m_widen;
  const float thumbX = m_inset + m_travel * along - extra * along;
  const float thumbW = m_thumbSize + extra;
  ColorSpec borderColor = colorSpecFromRole(ColorRole::Stroke);

  if (m_enabled) {
    if (hovered()) {
      borderColor = colorSpecFromRole(ColorRole::Fill3);
    } else if (m_checked) {
      borderColor = colorSpecFromRole(colors.trackOn);
    }
  }

  setFill(trackColor);
  setBorder(borderColor, Style::borderWidth);
  m_thumb->setPosition(thumbX, m_inset);

  auto thumbStyle = m_thumb->style();
  thumbStyle.fillMode = FillMode::Solid;
  thumbStyle.radius = m_thumbSize * 0.5F;
  m_thumb->setFrameSize(thumbW, m_thumbSize);
  thumbStyle.softness = 1.0F;
  thumbStyle.borderWidth = 0.0F;
  thumbStyle.fill = thumbColor;
  m_thumb->setStyle(thumbStyle);
  auto shadowStyle = thumbStyle;
  shadowStyle.fill = colorForRole(ColorRole::Shadow, this);
  shadowStyle.fill.a = isResolvedLightTheme() ? Tokens::elevationE1.keyLight : Tokens::elevationE1.keyDark;
  setDropShadow(shadowStyle, Tokens::elevationE1.keyBlur * m_scale, Tokens::elevationE1.keyY * m_scale);
  m_thumbShadow->setPosition(thumbX, m_inset + Tokens::elevationE1.keyY * m_scale);
  m_thumbShadow->setFrameSize(thumbW, m_thumbSize);
  m_thumbShadow->setStyle(shadowStyle);

  setOpacity(Style::enabledOpacity(m_enabled));
}
