#pragma once

#include "protocols/glass_material.h"

#include "render/core/render_styles.h"
#include "render/scene/node.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <optional>

class RectNode;

// A styled rectangle that keeps its internal RectNode sized to match itself.
// Use this anywhere you need a background or decorative shape in shell/widget
// code — not RectNode directly.
class Box : public Node {
public:
  Box();

  [[nodiscard]] const RoundedRectStyle& style() const noexcept;
  void setStyle(const RoundedRectStyle& style);

  void setFill(const ColorSpec& color);
  // Explicit fixed color.
  void setFill(const Color& color);
  // Glass material fill of `kind`; it follows the glass slider and reduce transparency live.
  void setGlassFill(glass::Kind kind);
  void setBorder(const ColorSpec& color, float width);
  void setBorder(const Color& color, float width);
  void clearBorder();
  void setRadius(float radius);
  void setRadii(const Radii& radii);
  void setCornerShapes(const CornerShapes& corners);
  void setLogicalInset(const RectInsets& inset);
  void setSoftness(float softness);
  void setNoAa(bool noAa);
  // Draws as the drop shadow of a shape `offsetY` above this box (see setDropShadow).
  void setShadow(float blur, float offsetY);
  // The fill fades from full at `radius` inside the edge to 0 at `radius` outside it.
  void setGlow(float radius);

  // Presets
  void setFlatStyle();
  // Section card background. The outline follows the [shell].card_borders
  // toggle unless a caller passes an explicit showBorder.
  void setCardStyle(float scale = 1.0F, float fillOpacity = 1.0F, bool showBorder = Style::cardBordersEnabled());
  void setPanelStyle(bool showBorder = true);
  // Dialog background. Dialogs always use an outline to separate them from
  // the same-colored parent surface beneath them.
  void setDialogStyle();

  void setSize(float width, float height) override;
  void setFrameSize(float width, float height);
  std::unique_ptr<Node> removeChild(Node* child) override;

private:
  void applyPalette();
  void onPaletteToneChanged() override { applyPalette(); }
  void resolveGlassFill();
  void syncStyle();

  RectNode* m_rect = nullptr;
  RoundedRectStyle m_style;
  ColorSpec m_fill = clearColorSpec();
  std::optional<glass::Kind> m_glassKind;
  ColorSpec m_border = clearColorSpec();
  float m_borderWidth = 0.0F;
  bool m_resolveFill = true;
  bool m_resolveBorder = true;
  Signal<>::ScopedConnection m_paletteConn;
};
