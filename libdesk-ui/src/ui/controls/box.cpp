#include "ui/controls/box.h"

#include "design_tokens.h"

#include "render/core/render_styles.h"
#include "render/scene/rect_node.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <memory>

Box::Box() {
  auto rect = std::make_unique<RectNode>();
  m_rect = static_cast<RectNode*>(addChild(std::move(rect)));
  m_style = m_rect->style();
  m_style.fill = resolveColorSpec(m_fill, this);
  syncStyle();
  m_paletteConn = paletteChanged().connect([this] { applyPalette(); });
}

const RoundedRectStyle& Box::style() const noexcept { return m_style; }

void Box::setStyle(const RoundedRectStyle& style) {
  m_style = style;
  m_glassKind.reset();
  m_resolveFill = false;
  m_resolveBorder = false;
  m_borderWidth = style.borderWidth;
  syncStyle();
}

void Box::setFill(const ColorSpec& color) {
  m_glassKind.reset();
  m_fill = color;
  m_resolveFill = true;
  applyPalette();
}

void Box::setFill(const Color& color) { setFill(fixedColorSpec(color)); }

void Box::setGlassFill(glass::Kind kind) {
  m_glassKind = kind;
  m_resolveFill = true;
  applyPalette();
}

void Box::setBorder(const ColorSpec& color, float width) {
  m_border = color;
  m_borderWidth = width;
  m_resolveBorder = true;
  applyPalette();
}

void Box::setBorder(const Color& color, float width) { setBorder(fixedColorSpec(color), width); }

void Box::clearBorder() {
  m_border = clearColorSpec();
  m_borderWidth = 0.0F;
  m_resolveBorder = true;
  applyPalette();
}

void Box::setRadius(float radius) {
  m_style.radius = radius;
  syncStyle();
}

void Box::setRadii(const Radii& radii) {
  m_style.radius = radii;
  syncStyle();
}

void Box::setCornerShapes(const CornerShapes& corners) {
  m_style.corners = corners;
  syncStyle();
}

void Box::setLogicalInset(const RectInsets& inset) {
  m_style.logicalInset = inset;
  syncStyle();
}

void Box::setSoftness(float softness) {
  m_style.softness = softness;
  syncStyle();
}

void Box::setShadow(float blur, float offsetY) {
  setDropShadow(m_style, blur, offsetY);
  syncStyle();
}

void Box::setGlow(float radius) {
  m_style.outerShadow = OuterShadow::Glow;
  m_style.softness = radius;
  syncStyle();
}

void Box::setNoAa(bool noAa) {
  m_style.noAa = noAa;
  syncStyle();
}

void Box::setSize(float w, float h) {
  Node::setSize(w, h);
  if (m_rect != nullptr) {
    m_rect->setFrameSize(w, h);
  }
}

void Box::setFrameSize(float w, float h) {
  Node::setFrameSize(w, h);
  if (m_rect != nullptr) {
    m_rect->setFrameSize(w, h);
  }
}

std::unique_ptr<Node> Box::removeChild(Node* child) {
  if (child == m_rect) {
    m_rect = nullptr;
  }
  return Node::removeChild(child);
}

void Box::resolveGlassFill() {
  if (m_glassKind.has_value()) {
    const ColorRole role = *m_glassKind == glass::Kind::Shape ? materialRole() : panelMaterialRole();
    m_fill = *m_glassKind == glass::Kind::Sheet && paletteTone() == PaletteTone::Scheme
        ? Style::windowGlassFill()
        : colorSpecFromRole(role, Style::glassMaterial(*m_glassKind, paletteTone()).tint);
  }
}

void Box::applyPalette() {
  resolveGlassFill();
  if (m_resolveFill) {
    m_style.fill = resolveColorSpec(m_fill, this);
    m_style.fillMode = FillMode::Solid;
  }
  if (m_resolveBorder) {
    m_style.border = resolveColorSpec(m_border, this);
    m_style.borderWidth = m_borderWidth;
  }
  syncStyle();
}

void Box::setFlatStyle() {
  m_glassKind.reset();
  m_fill = colorSpecFromRole(ColorRole::SolidRegular);
  m_border = colorSpecFromRole(ColorRole::Stroke);
  m_borderWidth = 0.0F;
  m_resolveFill = true;
  m_resolveBorder = true;
  m_style.fill = resolveColorSpec(m_fill, this);
  m_style.border = resolveColorSpec(m_border, this);
  m_style.borderWidth = m_borderWidth;
  m_style.fillMode = FillMode::Solid;
  m_style.corners = {};
  m_style.logicalInset = {};
  m_style.radius = 0;
  m_style.softness = 0;
  syncStyle();
}

void Box::setPanelStyle(bool showBorder) {
  m_glassKind = glass::Kind::Sheet;
  resolveGlassFill();
  if (showBorder) {
    m_border = colorSpecFromRole(ColorRole::Stroke);
    m_borderWidth = Style::borderWidth;
  } else {
    m_border = clearColorSpec();
    m_borderWidth = 0.0F;
  }
  m_resolveFill = true;
  m_resolveBorder = true;
  m_style.fill = resolveColorSpec(m_fill, this);
  m_style.border = resolveColorSpec(m_border, this);
  m_style.borderWidth = m_borderWidth;
  m_style.fillMode = FillMode::Solid;
  m_style.corners = {};
  m_style.logicalInset = {};
  m_style.radius = Style::scaledRadiusXl();
  m_style.softness = 1.0F;
  syncStyle();
}

void Box::setDialogStyle() {
  m_glassKind.reset();
  m_fill = colorSpecFromRole(ColorRole::Popover);
  m_border = colorSpecFromRole(ColorRole::Stroke);
  m_borderWidth = Style::borderWidth;
  m_resolveFill = true;
  m_resolveBorder = true;
  m_style.fill = resolveColorSpec(m_fill, this);
  m_style.border = resolveColorSpec(m_border, this);
  m_style.borderWidth = m_borderWidth;
  m_style.fillMode = FillMode::Solid;
  m_style.corners = {};
  m_style.logicalInset = {};
  m_style.radius = Style::scaledRadius(Tokens::componentDialogRadius);
  m_style.softness = 1.0F;
  syncStyle();
}

void Box::setCardStyle(float scale, float fillOpacity, bool showBorder) {
  setFill(colorSpecFromRole(ColorRole::Fill2, fillOpacity));
  if (showBorder) {
    setBorder(colorSpecFromRole(ColorRole::Stroke), Style::borderWidth);
  } else {
    clearBorder();
  }
  setRadius(Style::scaledRadiusXl(scale));
}

void Box::syncStyle() {
  if (m_rect == nullptr) {
    auto rect = std::make_unique<RectNode>();
    rect->setFrameSize(width(), height());
    m_rect = static_cast<RectNode*>(insertChildAt(0, std::move(rect)));
  }
  m_rect->setStyle(m_style);
}
