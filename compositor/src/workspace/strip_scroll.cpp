#include "core/animation.h"
#include "design_tokens.h"
#include "layout/scrolling.h"
#include "model/model_context.h"
#include "output/output.h"
#include "scene/scene_layers.h"
#include "scene/update_batch.h"
#include "settings/animation_settings.h"
#include "settings/appearance_settings.h"
#include "view/view.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace andromeda {

  std::pair<double, double> Workspace::layoutMotionProgress() const {
    const auto timeline = [](const AnimatedValue& value, bool physics, const MonotonicEasing& curve) {
      return physics ? std::clamp(value.current(), 0.0, 1.0) : curve.value(value.progress());
    };
    return {
        m_strip.released ? m_motion.progress.current()
                         : timeline(m_motion.progress, m_motion.progressPhysics, m_motion.geometryCurve),
        m_motion.size.animating() ? timeline(m_motion.size, m_motion.sizePhysics, m_motion.sizeCurve) : 1.0,
    };
  }

  double Workspace::shownScroll() const {
    if (m_motion.wait != LayoutMotion::Wait::None) {
      return m_strip.from;
    }
    if (m_motion.progress.animating()) {
      return std::lerp(m_strip.from, m_strip.to, layoutMotionProgress().first);
    }
    // Fullscreen columns move on their own, also when the strip holds nothing else.
    const bool vertical = scrollingVertical();
    for (const View* view : m_views) {
      if (view->mapped() && view->layoutFullscreen() && m_layout->columnOf(view) >= 0) {
        return m_strip.to
            + (vertical ? view->layoutTargetY() - view->layoutY() : view->layoutTargetX() - view->layoutX());
      }
    }
    return m_strip.to;
  }

  void Workspace::followScroll() {
    markArrange(false);
    m_strip.follow = true;
  }

  void Workspace::releaseScroll(double velocity) {
    markArrange(true);
    m_strip.release = velocity;
  }

  void Workspace::placeTiles(const wlr_box& usable, bool animate) {
    const std::optional<double> release = std::exchange(m_strip.release, std::nullopt);
    if (std::exchange(m_strip.follow, false) && !animate && moveTilesWithScroll(usable)) {
      return;
    }
    const double shown = shownScroll();
    applyTiledMotion(usable, animate);

    const ScrollingLayout* scrolling = scrollingLayout();
    const double target = scrolling != nullptr ? scrolling->scroll() : 0.0;
    const bool settles = animate && release && animationSettings().windowsMove.curve.easing == Easing::Spring;
    // Rulebook 7.8: under reduced motion a release settles on `close` and carries no speed.
    const bool reduced = appearanceSettings().reduceMotion;
    const SpringConfig spring = motionSpring(reduced ? Tokens::springClose : Tokens::springPage);
    const double speed = settles && !reduced ? *release : 0.0;
    const bool vertical = scrollingVertical();
    if (settles) {
      for (View* view : m_views) {
        if (view->mapped() && view->layoutFullscreen() && m_layout->columnOf(view) >= 0) {
          view->carryPosition(spring, vertical ? 0.0 : -speed, vertical ? -speed : 0.0);
        }
      }
    }
    if (!m_motion.progress.animating() && m_motion.wait == LayoutMotion::Wait::None) {
      m_strip.from = m_strip.to = target;
      m_strip.released = false;
      return;
    }
    // A motion past its start already headed for these slots and goes on.
    if (m_motion.progress.current() != 0.0) {
      return;
    }
    m_strip.from = shown;
    m_strip.to = target;
    m_strip.released = false;
    for (LayoutMotion::ViewEntry& entry : m_motion.views) {
      entry.stripFrom = (vertical ? entry.from.y : entry.from.x) + shown;
    }
    const double travel = target - shown;
    if (settles && m_motion.wait == LayoutMotion::Wait::None && std::abs(travel) >= 1.0) {
      m_motion.progress.snap(0.0);
      m_motion.progress.settleSpring(1.0, spring, speed / travel);
      m_motion.progressPhysics = true;
      m_strip.released = true;
    }
  }

  bool Workspace::moveTilesWithScroll(const wlr_box& usable) {
    const ScrollingLayout* scrolling = scrollingLayout();
    const bool running = m_motion.progress.animating() || m_motion.size.animating();
    if (scrolling == nullptr || !running || m_motion.wait != LayoutMotion::Wait::None) {
      return false;
    }
    const auto entryOf = [this](const View* view) {
      return std::ranges::find_if(m_motion.views, [view](const LayoutMotion::ViewEntry& entry) {
        return entry.view == view;
      });
    };
    const auto inStrip = [this](const View* view) {
      return view != nullptr
          && view->mapped()
          && view->tiled()
          && !view->layoutFullscreen()
          && m_layout->columnOf(view) >= 0;
    };
    // Anything but a moved strip (a new tile, another size) is a new layout, which the reflow handles.
    for (const View* view : m_views) {
      if (!inStrip(view)) {
        continue;
      }
      const wlr_box slot = tiledTargetBox(view, usable);
      const auto entry = entryOf(view);
      if (!view->positioned()
          || view->tiledOpeningDeferred()
          || slot.width <= 0
          || slot.height <= 0
          || (entry != m_motion.views.end() && (entry->to.width != slot.width || entry->to.height != slot.height))) {
        return false;
      }
    }

    const SceneUpdateBatch batch(m_group->model().layers.scene());
    const bool vertical = scrollingVertical();
    const double scroll = scrolling->scroll();
    const auto [position, size] = layoutMotionProgress();
    for (View* view : m_views) {
      if (!inStrip(view)) {
        continue;
      }
      const wlr_box slot = tiledTargetBox(view, usable);
      view->setLayoutTarget(slot.x, slot.y);
      const auto entry = entryOf(view);
      if (entry == m_motion.views.end()) {
        view->presentTiledBox(slot);
        continue;
      }
      (vertical ? entry->from.y : entry->from.x) = static_cast<int>(std::lround(entry->stripFrom - scroll));
      entry->to = slot;
      view->presentTiledBox(interpolateBox(entry->from, entry->to, position, size));
    }
    m_strip.from = m_strip.to = scroll;
    m_group->output()->requestFrame();
    return true;
  }

} // namespace andromeda
