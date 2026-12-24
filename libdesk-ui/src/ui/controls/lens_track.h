#pragma once

#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/lens_motion.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

// The one lens of a track (rulebook 6, P1): a lifted pane that travels between items. The edge toward the
// target leads on `snap`, the other edge trails on `trail`, so the pane stretches across the gap and settles.
// Lives in a parent that does not lay out its children; the caller owns the parent and the AnimationManager. Without
// an AnimationManager the pane jumps.
class LensTrack {
public:
  void attach(Node& parent, AnimationManager* animations, bool vertical, float scale) {
    m_scale = scale;
    m_startId = 0;
    m_endId = 0;
    m_fadeId = 0;
    // A pane that was on its way out does not come back with the new parent.
    if (std::exchange(m_fadingOut, false)) {
      m_shown = false;
    }
    m_start = m_targetStart;
    m_end = m_targetEnd;
    m_animations = animations;
    m_vertical = vertical;
    m_shadow = static_cast<Box*>(parent.addChild(ui::box({.visible = false, .participatesInLayout = false})));
    m_lens = static_cast<Box*>(parent.addChild(ui::box({.visible = false, .participatesInLayout = false})));
    applyStyle();
    if (m_shown) {
      apply();
    }
  }

  // For a parent that attached its lens before it joined a scene: later moves run on `animations`.
  void setAnimations(AnimationManager* animations) {
    if (m_animations == animations) {
      return;
    }
    if (m_lens != nullptr) {
      cancel();
    }
    m_animations = animations;
    m_start = m_targetStart;
    m_end = m_targetEnd;
    if (m_shown) {
      apply();
    }
  }

  // A flat pane: one fill, no edge, no shadow (the workspace capsule). Takes effect at attach() or restyle().
  void setFlat(std::optional<ColorSpec> fill) { m_flatFill = std::move(fill); }

  // A clear pane on a glass surface: light along its top and, fainter, its bottom edge, and no shadow, which would show
  // through it. Takes effect at attach() or restyle().
  void setGlass(bool glass) { m_glass = glass; }

  // For a pane that outlives a scale, theme, setFlat or setGlass change.
  void restyle(float scale) {
    m_scale = scale;
    applyStyle();
    if (m_shown) {
      apply();
    }
  }

  // Order the lens and its shadow under the track's items.
  void setZIndex(int z) {
    m_shadow->setZIndex(z);
    m_lens->setZIndex(z);
  }

  // `start`/`end` are main-axis edges; `cross`/`crossSize` place the pane on the other axis. `skips` says the move
  // passes over other items: the lens then jumps and fades in instead of sweeping over them.
  void moveTo(float start, float end, float cross, float crossSize, float radius, bool animate, bool skips = false) {
    if (m_lens == nullptr) {
      return;
    }
    // A pane fading out is caught where it is and travels on from there.
    if (m_fadingOut) {
      m_fadingOut = false;
      m_animations->cancel(m_fadeId);
      m_fadeId = 0;
      setOpacity(1.0F);
    }
    // A follow may have left the pane part-transparent; only a running fade owns the opacity.
    if (m_fadeId == 0 && opacity() != 1.0F) {
      setOpacity(1.0F);
    }
    if (m_shown && start == m_targetStart && end == m_targetEnd && cross == m_cross && crossSize == m_crossSize
        && radius == m_radius) {
      return;
    }
    m_cross = cross;
    m_crossSize = crossSize;
    m_radius = radius;
    m_targetStart = start;
    m_targetEnd = end;
    const bool first = !m_shown;
    m_shown = true;
    if (!animate || first || m_animations == nullptr) {
      cancel();
      m_start = start;
      m_end = end;
      apply();
      return;
    }
    if (MotionService::instance().reduced() || skips) {
      // Rulebook 7.8: the lens jumps and its new place fades in. A fade already running keeps going: the dots move the
      // lens every frame of their own travel.
      cancelTravel();
      m_start = start;
      m_end = end;
      apply();
      if (m_fadeId != 0) {
        return;
      }
      setOpacity(0.0F);
      m_fadeId = m_animations->drive(
          0, 0.0F, 1.0F, Style::spring(Tokens::springFade), [this](float v) { setOpacity(v); },
          [this] { m_fadeId = 0; }, m_lens
      );
      return;
    }
    const bool forward = end > m_end || start > m_start;
    const auto snap = Style::spring(Tokens::springSnap);
    const auto trail = Style::spring(Tokens::springTrail);
    m_startId = m_animations->drive(
        m_startId, m_start, start, forward ? trail : snap,
        [this](float v) {
          m_start = v;
          apply();
        },
        [this] { m_startId = 0; }, m_lens, std::exchange(m_startVelocity, 0.0F), Unit::Px, true
    );
    m_endId = m_animations->drive(
        m_endId, m_end, end, forward ? snap : trail,
        [this](float v) {
          m_end = v;
          apply();
        },
        [this] { m_endId = 0; }, m_lens, std::exchange(m_endVelocity, 0.0F), Unit::Px, true
    );
    if (m_startId == 0) {
      m_start = start;
    }
    if (m_endId == 0) {
      m_end = end;
    }
    apply();
  }

  // Puts the pane where an outside driver has it this frame (the compositor's workspace slide): no spring of its own.
  void follow(float start, float end, float cross, float crossSize, float radius, float opacity = 1.0F) {
    if (m_lens == nullptr) {
      return;
    }
    cancel();
    m_shown = true;
    m_cross = cross;
    m_crossSize = crossSize;
    m_radius = radius;
    m_start = m_targetStart = start;
    m_end = m_targetEnd = end;
    apply();
    setOpacity(opacity);
  }

  [[nodiscard]] LensMotion motion() const {
    return {
        .start = m_start,
        .end = m_end,
        .startVelocity = m_animations != nullptr ? m_animations->velocity(m_startId) : 0.0F,
        .endVelocity = m_animations != nullptr ? m_animations->velocity(m_endId) : 0.0F,
        .shown = m_shown && !m_fadingOut,
        .moving = m_startId != 0 || m_endId != 0,
    };
  }
  // The next animated moveTo() travels on from `motion`.
  void continueFrom(const LensMotion& motion) {
    if (m_lens == nullptr || !motion.shown) {
      return;
    }
    cancel();
    m_shown = true;
    m_start = m_targetStart = motion.start;
    m_end = m_targetEnd = motion.end;
    m_startVelocity = motion.startVelocity;
    m_endVelocity = motion.endVelocity;
  }

  // Main-axis edges as drawn now.
  [[nodiscard]] float start() const noexcept { return m_start; }
  [[nodiscard]] float end() const noexcept { return m_end; }
  [[nodiscard]] float opacity() const noexcept { return m_lens != nullptr ? m_lens->opacity() : 0.0F; }

  // Fades the pane out on spring.fade_out where it stands, then hides it; a moveTo before the end takes it back.
  void fadeOut() {
    if (m_lens == nullptr || !m_shown || m_fadingOut) {
      return;
    }
    if (m_animations == nullptr) {
      hide();
      return;
    }
    cancel();
    m_fadingOut = true;
    m_fadeId = m_animations->drive(
        0, opacity(), 0.0F, Style::spring(Tokens::springFadeOut), [this](float v) { setOpacity(v); },
        [this] {
          m_fadeId = 0;
          m_fadingOut = false;
          hide();
        },
        m_lens
    );
  }

  void hide() {
    cancel();
    m_fadingOut = false;
    m_shown = false;
    if (m_lens != nullptr) {
      m_lens->setVisible(false);
      m_shadow->setVisible(false);
    }
  }

private:
  void applyStyle() {
    m_shadow->setShadow(Tokens::elevationE1.keyBlur * m_scale, Tokens::elevationE1.keyY * m_scale);
    if (m_flatFill.has_value()) {
      m_lens->setFill(*m_flatFill);
      m_lens->setBorder(clearColorSpec(), 0.0F);
    } else if (m_glass) {
      m_glassHeight = 0.0F;
    } else {
      m_lens->setBorder(colorSpecFromRole(ColorRole::LensEdge), 0.5F * m_scale);
      m_lens->setFill(colorSpecFromRole(ColorRole::Lens));
    }
    m_shadow->setFill(colorSpecFromRole(
        ColorRole::Shadow, isResolvedLightTheme() ? Tokens::elevationE1.keyLight : Tokens::elevationE1.keyDark
    ));
  }

  // The edge light is a gradient over the pane's height, so it thins out where a round end turns away from it.
  void lightEdges(float height) {
    if (height == m_glassHeight || height <= 0.0F) {
      return;
    }
    m_glassHeight = height;
    const Color fill = resolveColorSpec(colorSpecFromRole(ColorRole::Lens), m_lens);
    const Color light = resolveColorSpec(colorSpecFromRole(ColorRole::LensEdge), m_lens);
    const auto lit = [&](float amount) {
      const float over = light.a * amount;
      const float alpha = over + fill.a * (1.0F - over);
      const auto mix = [&](float top, float under) {
        return alpha > 0.0F ? (top * over + under * fill.a * (1.0F - over)) / alpha : 0.0F;
      };
      return rgba(mix(light.r, fill.r), mix(light.g, fill.g), mix(light.b, fill.b), alpha);
    };
    const float line = std::min(0.5F, 1.5F * m_scale / height);
    m_lens->setStyle(RoundedRectStyle{
        .fill = fill,
        .fillMode = FillMode::LinearGradient,
        .gradientDirection = GradientDirection::Vertical,
        .gradientStops = {GradientStop{0.0F, lit(1.0F)}, GradientStop{line, fill}, GradientStop{1.0F - line, fill},
                          GradientStop{1.0F, lit(0.5F)}},
        .radius = m_radius,
    });
  }

  void cancel() {
    cancelTravel();
    if (m_animations != nullptr && m_fadeId != 0) {
      m_animations->cancel(m_fadeId);
      m_fadeId = 0;
      setOpacity(1.0F);
    }
  }

  void cancelTravel() {
    if (m_animations == nullptr) {
      return;
    }
    if (m_startId != 0) {
      m_animations->cancel(m_startId);
      m_startId = 0;
    }
    if (m_endId != 0) {
      m_animations->cancel(m_endId);
      m_endId = 0;
    }
  }

  void setOpacity(float opacity) {
    m_lens->setOpacity(opacity);
    m_shadow->setOpacity(opacity);
  }

  void apply() {
    const float len = std::max(0.0F, m_end - m_start);
    const float w = m_vertical ? m_crossSize : len;
    const float h = m_vertical ? len : m_crossSize;
    const float x = m_vertical ? m_cross : m_start;
    const float y = m_vertical ? m_start : m_cross;
    const float r = std::min(m_radius, std::min(w, h) * 0.5F);
    m_lens->setVisible(true);
    if (m_glass && !m_flatFill.has_value()) {
      lightEdges(h);
    }
    m_lens->setRadius(r);
    m_lens->setPosition(x, y);
    m_lens->setFrameSize(w, h);
    m_shadow->setVisible(!m_glass && !m_flatFill.has_value());
    m_shadow->setRadius(r);
    m_shadow->setPosition(x, y + Tokens::elevationE1.keyY * m_scale);
    m_shadow->setFrameSize(w, h);
  }

  AnimationManager* m_animations = nullptr;
  std::optional<ColorSpec> m_flatFill;
  bool m_glass = false;
  float m_glassHeight = 0.0F; // the height the edge light is drawn for; 0 = draw it anew
  Box* m_lens = nullptr;
  Box* m_shadow = nullptr;
  bool m_vertical = false;
  float m_scale = 1.0F;
  bool m_shown = false;
  bool m_fadingOut = false; // m_fadeId runs a fadeOut, not a fade-in
  float m_start = 0.0F;
  float m_end = 0.0F;
  float m_targetStart = 0.0F;
  float m_targetEnd = 0.0F;
  float m_startVelocity = 0.0F; // from continueFrom(), for the next move
  float m_endVelocity = 0.0F;
  float m_cross = 0.0F;
  float m_crossSize = 0.0F;
  float m_radius = 0.0F;
  AnimationManager::Id m_startId = 0;
  AnimationManager::Id m_endId = 0;
  AnimationManager::Id m_fadeId = 0;
};
