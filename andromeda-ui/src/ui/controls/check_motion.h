#pragma once

#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/scene/node.h"
#include "ui/style.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <utility>

// How far the mark of a checkbox or radio button is in, on snap (rulebook 7.5). `owner` holds this object.
class CheckMotion {
public:
  // The mark as shown, for a control that takes this one's place (ControlMotion).
  struct Motion {
    float shown = 0.0F;
    float velocity = 0.0F;
  };
  [[nodiscard]] Motion motion(const Node& owner) const {
    return {.shown = m_shown, .velocity = owner.animationManager() != nullptr ? owner.animationManager()->velocity(m_id) : 0.0F};
  }
  void continueFrom(Node& owner, const Motion& motion, bool on, std::function<void()> apply) {
    if (owner.animationManager() != nullptr && motion.shown != (on ? 1.0F : 0.0F)) {
      m_shown = motion.shown;
      set(owner, on, std::move(apply), motion.velocity);
    }
  }

  // `apply` paints the state on every step.
  void set(Node& owner, bool on, std::function<void()> apply, float velocity = 0.0F) {
    const float target = on ? 1.0F : 0.0F;
    if (owner.animationManager() == nullptr) {
      m_shown = target;
      apply();
      return;
    }
    const Unit unit = MotionService::instance().reduced() ? Unit::Opacity : Unit::Scale;
    m_id = owner.animationManager()->drive(
        m_id, m_shown, target, Style::spring(Tokens::springSnap),
        [this, apply = std::move(apply)](float shown) {
          m_shown = shown;
          apply();
        },
        [this] { m_id = 0; }, &owner, velocity, unit
    );
    owner.markPaintDirty();
  }

  [[nodiscard]] float opacity() const noexcept { return std::clamp(m_shown, 0.0F, 1.0F); }
  // Rulebook 7.8: reduced motion keeps the fade and drops the growth.
  [[nodiscard]] float scale() const noexcept { return MotionService::instance().reduced() ? 1.0F : std::max(m_shown, 0.0F); }

private:
  float m_shown = 0.0F;
  std::uint32_t m_id = 0;
};
