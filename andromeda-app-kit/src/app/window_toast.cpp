#include "app/window_toast.h"

#include "render/animation/animation_manager.h"
#include "render/scene/node.h"
#include "tokens/toast.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

WindowToast::WindowToast(AnimationManager& animations, std::function<void()> changed, std::function<void()> left)
    : m_animations(animations), m_changed(std::move(changed)), m_left(std::move(left)), m_grown(Tokens::motionFaceScale) {}

void WindowToast::show(std::string text, std::string actionLabel, std::function<void()> action) {
  m_text = std::move(text);
  m_actionLabel = std::move(actionLabel);
  m_action = std::move(action);
  m_wanted = true;
}

void WindowToast::hide() {
  m_wanted = false;
  animate();
  m_changed(); // a timer calls this: without a frame the motion never starts
}

void WindowToast::attach(Node& content, Renderer& renderer, float scale, float width, float height) {
  m_content = &content;
  m_capsule = nullptr; // it went with the scene before this one
  m_scale = scale;
  m_width = width;
  m_height = height;
  if (m_wanted || m_fadeAnim != 0) {
    addCapsule(renderer);
  }
  if (m_wanted) {
    animate();
  }
}

void WindowToast::detach() {
  m_content = nullptr;
  m_capsule = nullptr;
}

void WindowToast::resize(float width, float height) {
  m_width = width;
  m_height = height;
  place();
}

void WindowToast::close() {
  m_animations.cancel(std::exchange(m_growAnim, 0));
  m_animations.cancel(std::exchange(m_fadeAnim, 0));
  m_wanted = false;
  detach();
}

void WindowToast::place() {
  if (m_capsule != nullptr) {
    m_capsule->setPosition(std::round((m_width - m_capsule->width()) / 2.0F),
                           std::round(m_height
                                      - (m_instead > 0.0F ? m_instead : std::max((Tokens::spaceP40 + Tokens::spaceP4) * m_scale, m_bottom + Tokens::spaceP12 * m_scale))
                                      - m_capsule->height()));
  }
}

std::unique_ptr<Node> WindowToast::sync(Renderer& renderer) {
  if (m_content == nullptr || (!m_wanted && m_fadeAnim != 0)) {
    return nullptr;
  }
  std::unique_ptr<Node> old = m_capsule != nullptr ? m_content->removeChild(m_capsule) : nullptr;
  m_capsule = nullptr;
  if (m_wanted) {
    addCapsule(renderer);
    animate();
  } else {
    m_action = {};
    m_opacity = 0.0F;
    m_grown = Tokens::motionFaceScale;
  }
  return old;
}

void WindowToast::addCapsule(Renderer& renderer) {
  const float s = m_scale;
  const float h = Tokens::componentToastHeight * s;
  auto root = ui::node({.participatesInLayout = false});
  auto card = ui::row({.align = FlexAlign::Center,
                       .gap = Tokens::spaceP12 * s,
                       .fill = colorSpecFromRole(ColorRole::Popover),
                       .radius = h / 2.0F,
                       .maxWidth = m_width - Tokens::spaceP32 * s,
                       .height = h});
  card->setPadding(0.0F, Tokens::spaceP8 * s, 0.0F, Tokens::spaceP16 * s);
  float available = m_width - (Tokens::spaceP32 + Tokens::spaceP16 + Tokens::spaceP8) * s;
  std::unique_ptr<Button> button;
  if (m_action) {
    button = ui::button({.text = m_actionLabel,
                         .variant = ButtonVariant::Default,
                         .radius = Tokens::sizeControlS * s / 2.0F,
                         .height = Tokens::sizeControlS * s,
                         .onClick = [this] {
                           if (auto invoke = std::exchange(m_action, {})) {
                             invoke();
                           }
                         }});
    available -= button->measure(renderer, {}).width + Tokens::spaceP12 * s;
  }
  card->addChild(ui::label({
      .text = m_text,
      .fontSize = Style::fontSizeBody * s,
      .fontWeight = FontWeight::Medium,
      .color = colorSpecFromRole(ColorRole::Label1),
      .maxWidth = std::max(1.0F, available),
      .maxLines = 1,
      .ellipsize = TextEllipsize::End,
  }));
  if (button) {
    card->addChild(std::move(button));
  }
  card->layout(renderer);
  const float w = card->width();

  auto shadow = ui::box({.fill = colorSpecFromRole(ColorRole::Shadow, isResolvedLightTheme() ? Tokens::elevationE3.keyLight
                                                                                             : Tokens::elevationE3.keyDark),
                         .radius = h / 2.0F});
  shadow->setShadow(Tokens::elevationE3.keyBlur * s, Tokens::elevationE3.keyY * s);
  shadow->setFrameSize(w, h);
  shadow->setPosition(0.0F, Tokens::elevationE3.keyY * s);
  root->addChild(std::move(shadow));
  root->addChild(std::move(card));
  root->setFrameSize(w, h);
  root->setZIndex(30);
  m_capsule = m_content->addChild(std::move(root));
  place();
  apply();
}

void WindowToast::animate() {
  const float opacity = m_wanted ? 1.0F : 0.0F;
  const float grown = m_wanted ? 1.0F : static_cast<float>(Tokens::motionFaceScale);
  m_growAnim = m_animations.drive(
      m_growAnim, m_grown, grown, Style::spring(m_wanted ? Tokens::springOpen : Tokens::springClose),
      [this](float v) {
        m_grown = v;
        apply();
      },
      [this] { m_growAnim = 0; }, nullptr, 0.0F, Unit::Scale, true);
  m_fadeAnim = m_animations.drive(
      m_fadeAnim, m_opacity, opacity, Style::spring(m_wanted ? Tokens::springFade : Tokens::springFadeOut),
      [this](float v) {
        m_opacity = v;
        apply();
      },
      [this] {
        m_fadeAnim = 0;
        if (!m_wanted) {
          m_left();
        }
      });
}

void WindowToast::apply() {
  if (m_capsule != nullptr) {
    m_capsule->setScale(m_grown);
    m_capsule->setOpacity(m_opacity);
    m_changed();
  }
}
