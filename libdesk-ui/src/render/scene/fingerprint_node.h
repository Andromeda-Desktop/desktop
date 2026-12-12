#pragma once

#include "render/core/color.h"
#include "render/core/render_styles.h"
#include "render/scene/node.h"

#include <algorithm>

// A drawn enrollment figure (a fingerprint, or a face in a scan ring) whose arcs fill one after another as progress
// goes from 0 to 1.
class FingerprintNode : public Node {
public:
  FingerprintNode() : Node(NodeType::Fingerprint) {}

  void setFigure(BiometricFigure figure) {
    if (m_style.figure == figure) {
      return;
    }
    m_style.figure = figure;
    markPaintDirty();
  }
  void setTrackColor(const Color& color) {
    if (m_style.track == color) {
      return;
    }
    m_style.track = color;
    markPaintDirty();
  }
  void setFillColor(const Color& color) {
    if (m_style.fill == color) {
      return;
    }
    m_style.fill = color;
    markPaintDirty();
  }
  void setStroke(float stroke) {
    if (m_style.stroke == stroke) {
      return;
    }
    m_style.stroke = stroke;
    markPaintDirty();
  }
  void setProgress(float progress) {
    const float clamped = std::clamp(progress, 0.0F, 1.0F);
    if (m_style.progress == clamped) {
      return;
    }
    m_style.progress = clamped;
    markPaintDirty();
  }

  void setGlow(float glow) {
    const float clamped = std::clamp(glow, 0.0F, 1.0F);
    if (m_style.glow == clamped) {
      return;
    }
    m_style.glow = clamped;
    markPaintDirty();
  }

  void setSmile(float smile) {
    const float clamped = std::clamp(smile, 0.0F, 1.0F);
    if (m_style.smile == clamped) {
      return;
    }
    m_style.smile = clamped;
    markPaintDirty();
  }

  [[nodiscard]] const FingerprintStyle& style() const noexcept { return m_style; }

private:
  FingerprintStyle m_style;
};
