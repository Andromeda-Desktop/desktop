#include "ui/controls/fingerprint.h"

#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/core/color.h"
#include "render/scene/fingerprint_node.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>

namespace {

  constexpr float kDefaultSize = 160.0F;
  // Stroke as a share of the size: 2.6 px at 144.
  constexpr float kStrokeShare = 0.018F;
  constexpr float kRejectMs = 520.0F;
  constexpr float kShakeCycles = 3.0F;
  // Peak shake offset as a share of the size.
  constexpr float kShakeShare = 0.045F;
  // The success glow: up to full in the first part, then down to the halo that stays.
  constexpr float kGlowMs = 1500.0F;
  constexpr float kGlowRise = 0.22F;
  constexpr float kGlowRest = 0.45F;
  // The face's smile when the last step is in, as a share of the full smile; celebrate() adds the rest.
  constexpr float kStepSmile = 0.6F;

  float glowAt(float t) {
    if (t < kGlowRise) {
      const float u = t / kGlowRise;
      return u * (2.0F - u);
    }
    const float u = (t - kGlowRise) / (1.0F - kGlowRise);
    const float ease = u * u * (3.0F - 2.0F * u);
    return 1.0F - (1.0F - kGlowRest) * ease;
  }

} // namespace

Fingerprint::Fingerprint() {
  m_paletteConn = paletteChanged().connect([this] { applyPalette(); });
  auto node = std::make_unique<FingerprintNode>();
  node->setParticipatesInLayout(false);
  m_node = static_cast<FingerprintNode*>(addChild(std::move(node)));
  m_size = kDefaultSize;
  m_node->setStroke(m_size * kStrokeShare);
  applyPalette();
  syncGeometry();
}

void Fingerprint::setFigure(BiometricFigure figure) { m_node->setFigure(figure); }

void Fingerprint::setFingerprintSize(float size) {
  m_size = std::max(16.0F, size);
  m_node->setStroke(m_size * kStrokeShare);
  markLayoutDirty();
}

void Fingerprint::setStroke(float stroke) { m_node->setStroke(std::max(1.0F, stroke)); }

void Fingerprint::setProgress(float progress) {
  const float target = std::clamp(progress, 0.0F, 1.0F);
  if (target == m_target && (m_progressAnimId != 0 || m_shown == target)) {
    return;
  }
  m_target = target;
  AnimationManager* animations = animationManager();
  if (target < 1.0F) {
    if (animations != nullptr && m_glowAnimId != 0) {
      animations->cancel(m_glowAnimId);
      m_glowAnimId = 0;
    }
    m_node->setGlow(0.0F);
    m_delight = 0.0F;
    applySmile();
  }
  if (animations == nullptr || target < m_shown) {
    if (animations != nullptr && m_progressAnimId != 0) {
      animations->cancel(m_progressAnimId);
      m_progressAnimId = 0;
    }
    applyProgress(target);
    return;
  }
  m_progressAnimId = animations->drive(
      m_progressAnimId, m_shown, target, Style::spring(Tokens::springMove),
      [this](float value) { applyProgress(value); }, [this] { m_progressAnimId = 0; }, this, 0.0F, Unit::Progress
  );
  markPaintDirty();
}

void Fingerprint::setTrackColor(const ColorSpec& color) {
  m_track = color;
  applyPalette();
}

void Fingerprint::setFillColor(const ColorSpec& color) {
  m_fill = color;
  applyPalette();
}

void Fingerprint::reject() {
  AnimationManager* animations = animationManager();
  if (animations == nullptr) {
    return;
  }
  if (m_shakeAnimId != 0) {
    animations->cancel(m_shakeAnimId);
  }
  const bool shake = MotionService::instance().enabled() && !MotionService::instance().reduced();
  // Timer: a fixed-length effect, like a spinner turn, not motion between two states.
  m_shakeAnimId = animations->animateTimer(
      0.0F, 1.0F, kRejectMs, Easing::Linear,
      [this, shake](float t) {
        const float decay = (1.0F - t) * (1.0F - t);
        const float offset =
            shake ? m_size * kShakeShare * std::sin(t * kShakeCycles * 2.0F * std::numbers::pi_v<float>) * decay : 0.0F;
        m_node->setTranslation(offset, 0.0F);
        m_flash = 1.0F - t;
        applyPalette();
      },
      [this] {
        m_shakeAnimId = 0;
        m_node->setTranslation(0.0F, 0.0F);
        m_flash = 0.0F;
        applyPalette();
      },
      this
  );
}

void Fingerprint::celebrate() {
  AnimationManager* animations = animationManager();
  const bool motion = MotionService::instance().enabled() && !MotionService::instance().reduced();
  if (animations == nullptr || !motion) {
    m_node->setGlow(kGlowRest);
    m_delight = 1.0F;
    applySmile();
    markPaintDirty();
    return;
  }
  if (m_glowAnimId != 0) {
    animations->cancel(m_glowAnimId);
  }
  // Timer: a fixed-length effect (rise, then settle), not motion between two states.
  m_glowAnimId = animations->animateTimer(
      0.0F, 1.0F, kGlowMs, Easing::Linear,
      [this](float t) {
        m_node->setGlow(glowAt(t));
        // The smile opens with the rise of the glow.
        const float u = std::min(t / kGlowRise, 1.0F);
        m_delight = u * u * (3.0F - 2.0F * u);
        applySmile();
        markPaintDirty();
      },
      [this] {
        m_glowAnimId = 0;
        m_node->setGlow(kGlowRest);
        m_delight = 1.0F;
        applySmile();
      },
      this
  );
}

void Fingerprint::applyProgress(float progress) {
  m_shown = progress;
  m_node->setProgress(progress);
  applySmile();
  markPaintDirty();
}

void Fingerprint::applySmile() {
  m_node->setSmile(kStepSmile * m_shown + (1.0F - kStepSmile) * m_delight);
}

void Fingerprint::applyPalette() {
  if (m_node == nullptr) {
    return;
  }
  Color track = resolveColorSpec(m_track, this);
  if (m_flash > 0.0F) {
    const Color danger = resolveColorSpec(colorSpecFromRole(ColorRole::Danger), this);
    track = lerpColor(track, danger, m_flash);
  }
  m_node->setTrackColor(track);
  m_node->setFillColor(resolveColorSpec(m_fill, this));
  markPaintDirty();
}

LayoutSize Fingerprint::doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) {
  return constraints.constrain(LayoutSize{m_size, m_size});
}

void Fingerprint::doLayout(Renderer& /*renderer*/) { syncGeometry(); }

void Fingerprint::syncGeometry() {
  setSize(m_size, m_size);
  m_node->setFrameSize(m_size, m_size);
  m_node->setPosition(0.0F, 0.0F);
}
