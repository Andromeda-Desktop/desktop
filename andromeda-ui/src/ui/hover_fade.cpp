#include "ui/hover_fade.h"

#include "design_tokens.h"
#include "render/scene/node.h"
#include "ui/style.h"

#include <algorithm>
#include <utility>

HoverFade::HoverFade(Node& owner, std::function<void(float)> apply) : m_owner(owner), m_apply(std::move(apply)) {}

desk::motion::SpringConfig HoverFade::spring(bool in) {
  return Style::spring(in ? Tokens::springFadeOut : Tokens::springFade);
}

void HoverFade::set(bool hovered) {
  if (m_hovered != hovered) {
    m_hovered = hovered;
    run();
  }
}

void HoverFade::takeOver(float value) {
  m_value = value;
  m_apply(value);
  run();
}

void HoverFade::run() {
  const float target = m_hovered ? 1.0F : 0.0F;
  const auto apply = [this](float value) {
    m_value = std::clamp(value, 0.0F, 1.0F);
    m_apply(m_value);
  };
  AnimationManager* manager = m_owner.animationManager();
  if (manager == nullptr) {
    apply(target);
    return;
  }
  m_animation = manager->drive(m_animation, m_value, target, spring(m_hovered), apply, {}, &m_owner);
  // A surface at rest ticks only after a paint request.
  m_owner.markPaintDirty();
}
