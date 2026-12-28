#include "config/effects.h"
#include "core/animation.h"
#include "design_tokens.h"
#include "scene/animation_settings.h"
#include "scene/effect_draw.h"
#include "scene/effect_registry.h"
#include "view/close_snapshots.h"
#include "view/view.h"
#include "view/window_motion.h"
#include "workspace/workspace.h"

#include <cmath>

namespace andromeda {

  wlr_box View::openingRestBox() const {
    if (layoutFullscreen()) {
      return fullscreenLayoutBox();
    }
    if (!tiled()) {
      return {layoutTargetX(), layoutTargetY(), m_presentation.width(), m_presentation.height()};
    }
    return m_presentedTiledBox;
  }

  std::array<double, 4> View::shownSpeed() const {
    if (openingInsetActive()) {
      const wlr_box rest = openingRestBox();
      wlr_box from = m_openingFrom.value_or(wlr_box{});
      if (!m_openingFrom) {
        from.width = static_cast<int>(std::lround(rest.width * m_openingScale));
        from.height = static_cast<int>(std::lround(rest.height * m_openingScale));
        from.x = rest.x + (rest.width - from.width) / 2;
        from.y = rest.y + (rest.height - from.height) / 2 + m_openingSlide;
      }
      return boxSpeed(from, rest, m_fade.velocity());
    }
    const std::array<double, 2> size = m_presentation.speed();
    return {
        m_posX.animating() ? m_posX.velocity() : 0.0, m_posY.animating() ? m_posY.velocity() : 0.0, size[0], size[1]
    };
  }

  void View::minimizeIntoDock() {
    const std::array<double, 4> speed = shownSpeed();
    m_minimizeSnapshot = beginCloseAnimation();
    if (m_minimizeSnapshot != kInvalidCloseSnapshot && m_dockIconBox && mayMove()) {
      m_closeSnapshots.setTarget(m_minimizeSnapshot, *m_dockIconBox, speed);
    }
    // The snapshot goes on from here; the hidden window rests where the next restore brings it.
    if (m_posX.animating() || m_posY.animating()) {
      snapPosition(layoutTargetX(), layoutTargetY());
    }
    if (m_fade.animating() || m_presentation.animating()) {
      cancelFadeAnimation();
      cancelSizeAnimation();
    }
  }

  void View::restoreFromDock() {
    std::optional<WindowMotion> from =
        m_closeSnapshots.take(std::exchange(m_minimizeSnapshot, kInvalidCloseSnapshot));
    if (!shown()) {
      return;
    }
    const auto& animation = animationSettings();
    const auto& open = animation.windowsIn;
    if (!from
        || !animation.enabled
        || !open.enabled
        || open.style == "none"
        || effectRegistry().animationEffect(AnimationEvent::WindowsIn) != nullptr) {
      startOpenAnimation(m_dockIconBox);
      syncAnimationEffects();
      return;
    }
    const SpringConfig spring =
        open.curve.easing == Easing::Spring ? open.curve.spring : motionSpring(Tokens::springOpen);
    const wlr_box rest = openingRestBox();
    if (!mayMove()) {
      // Only the opacity goes on from the snapshot.
      from->box = rest;
      from->speed = {};
    }
    const bool floats = !tiled() && !layoutFullscreen();
    m_customFade = false;
    m_openingScale = 1.0;
    m_openingSlide = 0;
    m_openingFrom.reset();
    m_fade.snap(0.0);
    m_fade.settleSpring(1.0, spring, floats ? 0.0 : progressSpeed(from->box, rest, from->speed));
    m_restoreAlpha.snap(from->alpha);
    if (from->alpha < 1.0) {
      m_restoreAlpha.settleSpring(1.0, motionSpring(Tokens::springFade), from->alphaSpeed);
    }
    m_restoreTransition = m_fade.transitionId();
    settleFocusChrome();
    setFadeAlpha(static_cast<float>(from->alpha));
    if (floats) {
      setScenePosition(from->box.x, from->box.y);
      m_posX.snap(from->box.x);
      m_posY.snap(from->box.y);
      m_posX.settleSpring(rest.x, spring, from->speed[0]);
      m_posY.settleSpring(rest.y, spring, from->speed[1]);
      m_presentation.setSize(from->box.width, from->box.height);
      m_presentation.settleTo(rest.width, rest.height, spring, {from->speed[2], from->speed[3]});
      applyPresentedSize();
    } else {
      m_openingFrom = from->box;
      if (tiled()) {
        presentTiledBox(rest);
      } else {
        presentBox(rest);
      }
    }
    syncAnimationEffects();
    scheduleFrame();
  }

  void View::fadeDragOpacity(double opacity) {
    if (!animationSettings().enabled || !mapped()) {
      m_dragOpacity.snap(opacity);
    } else if (m_dragOpacity.target() != opacity) {
      const bool rising = opacity > m_dragOpacity.target();
      m_dragOpacity.steerSpring(opacity, motionSpring(rising ? Tokens::springFade : Tokens::springFadeOut));
      scheduleFrame();
    }
  }

  bool View::tickDragOpacity(double nowMsec) {
    if (!m_dragOpacity.tick(nowMsec)) {
      return false;
    }
    setFadeAlpha(m_fadeAlpha);
    return m_dragOpacity.animating();
  }

  float View::openingAlpha(double nowMsec) {
    if (!restoresAlpha()) {
      return fadeCurve(fadeFacts(), static_cast<float>(m_fade.current()));
    }
    m_restoreAlpha.tick(nowMsec);
    return m_fade.animating() ? static_cast<float>(m_restoreAlpha.current()) : 1.0F;
  }

} // namespace andromeda
