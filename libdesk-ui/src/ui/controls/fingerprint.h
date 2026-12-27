#pragma once

#include "core/signal.h"
#include "render/core/render_styles.h"
#include "render/scene/node.h"
#include "ui/palette.h"

#include <cstdint>

class FingerprintNode;

// An enrollment drawing that fills part by part as enrollment progresses (the Android enrollment look): a fingerprint
// that fills ridge by ridge, or with setFigure(BiometricFigure::Face) a face whose scan ring fills dash by dash before
// the face itself, and whose mouth is a level line at first, curves a little more with each step and reaches the full
// smile in celebrate(). setProgress eases to the new value on a spring; reject() shakes it and tints the unfilled parts red
// for a moment; celebrate() makes the finished drawing glow. Leave a margin of about a tenth of the size around it for
// the glow.
class Fingerprint : public Node {
public:
  Fingerprint();

  void setFigure(BiometricFigure figure);
  void setFingerprintSize(float size);
  void setStroke(float stroke);
  // 0..1. Animated from the shown value; a lower value (a restart) jumps.
  void setProgress(float progress);
  void setTrackColor(const ColorSpec& color);
  void setFillColor(const ColorSpec& color);
  // A rejected touch: a short horizontal shake and a red flash of the unfilled ridges. Reduced motion: the flash only.
  void reject();
  // The enrollment succeeded: the ridges glow up, then settle to a soft halo that stays. setProgress below 1 clears it.
  void celebrate();

  [[nodiscard]] float fingerprintSize() const noexcept { return m_size; }
  [[nodiscard]] float progress() const noexcept { return m_target; }

protected:
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doLayout(Renderer& renderer) override;

private:
  void applyPalette();
  void onPaletteToneChanged() override { applyPalette(); }
  void applyProgress(float progress);
  void applySmile();
  void syncGeometry();

  FingerprintNode* m_node = nullptr;
  ColorSpec m_track = colorSpecFromRole(ColorRole::Label3);
  ColorSpec m_fill = colorSpecFromRole(ColorRole::Accent);
  Signal<>::ScopedConnection m_paletteConn;
  float m_size = 160.0F;
  float m_shown = 0.0F;
  float m_target = 0.0F;
  // 0 = track colour, 1 = danger colour.
  float m_flash = 0.0F;
  // 0..1: how far celebrate() has taken the face from the smile of the last step to the full smile.
  float m_delight = 0.0F;
  std::uint32_t m_progressAnimId = 0;
  std::uint32_t m_shakeAnimId = 0;
  std::uint32_t m_glowAnimId = 0;
};
