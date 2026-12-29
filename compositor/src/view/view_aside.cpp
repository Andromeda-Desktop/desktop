// The view around a fullscreen game: its picture shrinks to a box and the shell draws the game's tools around it. The
// window keeps its size, its state and its place in the layout, so the game notices nothing and draws on.
#include "settings/animation_settings.h"
#include "view/view.h"

#include <cmath>

namespace andromeda {

  void View::setAside(const std::optional<wlr_box>& box) {
    if (box && (!mapped() || !layoutFullscreen() || box->width <= 0 || box->height <= 0)) {
      return;
    }
    if (!box && !m_aside) {
      return;
    }
    if (box) {
      m_aside = *box;
    }
    const auto& animation = animationSettings();
    const auto& resize = animation.windowsResize;
    const double target = box ? 1.0 : 0.0;
    if (!animation.enabled || !resize.enabled || !m_onActiveWorkspace) {
      m_asideProgress.snap(target);
      applyAside();
      return;
    }
    m_asideProgress.retarget(target, resize.durationMs, resize.curve);
    scheduleFrame();
  }

  void View::dropAside() {
    m_aside.reset();
    m_asideProgress.snap(0.0);
  }

  bool View::tickAside(double nowMsec) {
    if (m_asideProgress.tick(nowMsec)) {
      applyAside();
    }
    return m_asideProgress.animating();
  }

  void View::applyAside() {
    if (m_aside && !m_asideProgress.animating() && m_asideProgress.target() == 0.0) {
      // Full size again: the client's own buffer, unscaled, which a display can scan out.
      m_aside.reset();
      resetPresentedSurface();
    }
    syncOwnedPresentation();
    scheduleFrame();
  }

  wlr_box View::asideBox(int width, int height) const {
    if (!m_aside) {
      return {.x = 0, .y = 0, .width = width, .height = height};
    }
    const auto between = [progress = m_asideProgress.current()](int from, int to) {
      return static_cast<int>(std::lround(std::lerp(static_cast<double>(from), static_cast<double>(to), progress)));
    };
    // Its edges move, not its size, so that opposite edges never round apart.
    const int left = between(0, m_aside->x);
    const int top = between(0, m_aside->y);
    return {
        .x = left,
        .y = top,
        .width = std::max(1, between(width, m_aside->x + m_aside->width) - left),
        .height = std::max(1, between(height, m_aside->y + m_aside->height) - top),
    };
  }

} // namespace andromeda
