#include "view/decoration.h"

#include "config/config.h"
#include "scene/border_rect.h"
#include "scene/color.h"
#include "view/border_ring.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <span>

// clang-format off
#include "wlr.h"
// clang-format on

namespace andromeda {
  namespace {
    // Inactive windows keep this share of the shadow strength.
    constexpr float kInactiveShadow = 0.5F;
    // The window edge is a highlight, never a border: white at 12 % on the top edge, falling to 2 % at the bottom, in
    // both schemes, like light catching the edge. Black windows keep an edge on black; light ones rely on the shadow.
    constexpr float kHairlineAlpha = 0.12F;
    constexpr float kHairlineFade = 0.85F;
  } // namespace


  // Borders
  void ViewDecoration::ensureBorders(wlr_scene_tree* parent) {
    if (m_borderTree != nullptr) {
      return;
    }
    m_borderTree = wlr_scene_tree_create(parent);
    float innerColor[4];
    float outerColor[4];
    premultiplied(innerColor, config().colors.border.unfocused, 1.0F);
    premultiplied(outerColor, config().colors.border.outer, 1.0F);
    m_border = wlr_scene_border_create(m_borderTree, innerColor, outerColor);
    const float none[4] = {0.0F, 0.0F, 0.0F, 0.0F};
    m_hairline = wlr_scene_rect_create(m_borderTree, 0, 0, none);
    // It sits above the client edge, so clicks on the window's outer pixel must reach the window.
    m_hairline->accepts_input = false;
    wlr_scene_rect_set_fade(m_hairline, kHairlineFade);
    wlr_scene_rect_set_ring(m_hairline, 1);
    setHairlineAlpha(1.0F);
    // The punched hole protects client content, so keep the border above the
    // toplevel surface that would otherwise cover its outermost pixels.
    wlr_scene_node_raise_to_top(&m_borderTree->node);
  }

  bool ViewDecoration::bordersVisible() const { return m_borderTree != nullptr && m_borderTree->node.enabled; }

  void ViewDecoration::setBordersEnabled(bool enabled) {
    if (m_borderTree != nullptr) {
      wlr_scene_node_set_enabled(&m_borderTree->node, enabled);
    }
  }

  void ViewDecoration::updateBorderGeometry(int contentWidth, int contentHeight, int topExtension) {
    if (m_border == nullptr) {
      return;
    }

    wlr_scene_node_set_position(&m_borderTree->node, 0, -topExtension);
    if (m_hairline != nullptr) {
      const int width = contentWidth;
      const int height = contentHeight + topExtension;
      // The content corner, as View::surfaceRadius rounds it.
      const int radius = nestedRadius(m_cornerRadius, totalBorderWidth());
      const int inner = std::max(0, radius - 1);
      wlr_scene_rect_set_size(m_hairline, width, height);
      wlr_scene_rect_set_corner_radius(m_hairline, radius);
      wlr_scene_rect_set_clipped_region(
          m_hairline,
          clipped_region{
              .area = {1, 1, std::max(0, width - 2), std::max(0, height - 2)},
              .corners = corner_radii_new(inner, inner, inner, inner),
          }
      );
    }
    applyBorderGeometry(
        m_border,
        makeBorderRing(
            contentWidth, contentHeight + topExtension, m_cornerRadius, m_borderWidth, m_outerBorderWidth,
            m_borderPadding
        ),
        m_borderWidth, m_outerBorderWidth
    );
  }

  void ViewDecoration::setBorderColor(bool focused, float alpha) {
    if (m_borderTree == nullptr) {
      return;
    }
    setBorderRawColor(focused ? m_borderColors.focused : m_borderColors.unfocused, alpha);
  }

  void ViewDecoration::setFocusLevel(float level) {
    const float scale = config().appearance.shadow.dimUnfocused ? std::lerp(kInactiveShadow, 1.0F, level) : 1.0F;
    if (scale != m_shadowFocusScale) {
      m_shadowFocusScale = scale;
      m_shadow.setAlpha(m_decorationAlpha * m_shadowFocusScale);
    }
  }

  bool ViewDecoration::focusLevelShows() const {
    return config().appearance.shadow.dimUnfocused && m_shadow.node() != nullptr && m_shadow.node()->node.enabled;
  }

  void ViewDecoration::setBorderRawColor(const std::array<float, 4>& baseColor, float alpha) {
    if (m_border == nullptr) {
      return;
    }
    float innerColor[4];
    float outerColor[4];
    premultiplied(innerColor, baseColor, alpha);
    premultiplied(outerColor, m_borderColors.outer, alpha);
    wlr_scene_border_set_colors(m_border, innerColor, outerColor);
    setHairlineAlpha(alpha);
  }

  void ViewDecoration::setHairlineAlpha(float alpha) {
    if (m_hairline == nullptr) {
      return;
    }
    const float a = kHairlineAlpha * alpha;
    wlr_scene_node_set_enabled(&m_hairline->node, config().appearance.windowEdge && a > 0.0F);
    const float color[4] = {a, a, a, a};
    wlr_scene_rect_set_color(m_hairline, color);
  }

  bool ViewDecoration::borderGeometryStale(int contentWidth, int contentHeight, int topExtension) const {
    if (m_border == nullptr) {
      return false;
    }
    const BorderRing ring = makeBorderRing(
        contentWidth, contentHeight + topExtension, m_cornerRadius, m_borderWidth, m_outerBorderWidth, m_borderPadding
    );
    return m_border->width != ring.box.width
        || m_border->height != ring.box.height
        || m_borderTree->node.y != -topExtension;
  }

  void ViewDecoration::snapshotBorders(
      wlr_scene_tree* snapshot, const std::array<float, 4>& innerColor, float opacity, std::vector<BorderSnapshot>& out
  ) const {
    if (!bordersVisible() || m_border == nullptr) {
      return;
    }
    // Straight colours at the opacity the ring is drawn with right now, so the fade starts from what is on screen
    // and stays in step with the content buffers, which keep their current opacity as their base.
    snapshotBorder(
        snapshot, *m_border, m_borderTree->node.x + m_border->node.x, m_borderTree->node.y + m_border->node.y,
        &m_borderTree->node,
        {
            .innerColor = innerColor,
            .outerColor = m_borderColors.outer,
            .innerWidth = m_borderWidth,
            .outerWidth = m_outerBorderWidth,
            .cornerRadius = m_cornerRadius,
            .padding = m_borderPadding,
        },
        opacity, out
    );
  }

  bool ViewDecoration::setBorderPadding(int padding) {
    if (padding == m_borderPadding) {
      return false;
    }
    m_borderPadding = padding;
    return true;
  }

  bool ViewDecoration::applyRule(const ResolvedWindowRule& rule, bool cardFrame) {
    const auto& border = config().colors.border;
    m_borderColors = {
        .focused = rule.borderColorFocused.value_or(border.focused),
        .unfocused = rule.borderColorUnfocused.value_or(border.unfocused),
        .outer = rule.borderColorOuter.value_or(border.outer),
    };
    m_ruleBlur = rule.blur;
    m_blurOptions = SurfaceBlurOptions{
        .ignoreAlpha = static_cast<float>(rule.blurIgnoreAlpha.value_or(0.0)),
        .enabled = rule.blur.value_or(false),
        .optimized = rule.blurOptimized,
    };
    m_popupBlurOptions = SurfaceBlurOptions{
        .ignoreAlpha = static_cast<float>(rule.blurIgnoreAlpha.value_or(0.0)),
        .enabled = rule.blurPopups.value_or(false),
        .optimized = rule.blurOptimized,
    };
    const auto& appearance = config().appearance;
    const int borderWidth = rule.borderWidth.value_or(appearance.borderWidth);
    const int outerBorderWidth = rule.outerBorderWidth.value_or(appearance.outerBorderWidth);
    const int cornerRadius = rule.cornerRadius.value_or(windowCornerRadius(appearance, cardFrame));
    const bool changed = borderWidth != m_borderWidth
        || outerBorderWidth != m_outerBorderWidth
        || cornerRadius != m_cornerRadius
        || rule.shadow != m_ruleShadow;
    m_borderWidth = borderWidth;
    m_outerBorderWidth = outerBorderWidth;
    m_cornerRadius = cornerRadius;
    m_ruleShadow = rule.shadow;
    m_shadow.setEnabled(rule.shadow);
    return changed;
  }

  // Blur
  SurfaceBlurOptions ViewDecoration::contentBlurOptions(const pixman_region32_t* clientRegion) const {
    SurfaceBlurOptions options = m_blurOptions;
    if (clientRegion != nullptr && pixman_region32_not_empty(clientRegion) && m_ruleBlur.value_or(true)) {
      // The region is the exact shape, so the alpha test must not cut a clear tint out of it.
      options.enabled = true;
      options.ignoreAlpha = 0.0F;
    }
    return options;
  }

  bool ViewDecoration::glassApartFromContent(
      wlr_surface* surface, const wlr_box& geometry, const pixman_region32_t* clientRegion, bool joins
  ) const {
    const SurfaceBlurOptions options = contentBlurOptions(clientRegion);
    return m_blur.wanted(options, 1.0F, surface, geometry) && (!joins || !m_blur.joinsContent(options));
  }

  void ViewDecoration::updateBlur(
      wlr_scene_tree* tree, wlr_surface* surface, const wlr_box& nodeBox, const wlr_box& geometry,
      fx_corner_radii corners, const wlr_box* clip, float surfaceOpacity, float blurAlpha,
      const pixman_region32_t* clientRegion, bool frameClip
  ) {
    m_blur.setAlpha(blurAlpha);
    m_blur.setMaterial(configWindowGlass());
    const bool regionSet = clientRegion != nullptr && pixman_region32_not_empty(clientRegion);
    const SurfaceBlurOptions options = contentBlurOptions(clientRegion);
    // A watched client asks for the complete frame. Let the same smooth clip shape the backdrop and the
    // content, rather than inferring another radius from integer strips. Keep any partial region intact.
    const pixman_box32_t bounds{0, 0, nodeBox.width, nodeBox.height};
    const bool fullFrame = frameClip && regionSet
        && pixman_region32_contains_rectangle(clientRegion, &bounds) == PIXMAN_REGION_IN;
    m_blur.update(
        tree, surface, nodeBox, geometry, corners, clip, options, surfaceOpacity, nullptr,
        regionSet && !fullFrame ? clientRegion : nullptr
    );
  }

  void ViewDecoration::hideBlur() {
    m_blur.hide();
    setDensityProbe(false);
  }

  namespace {
    // Window glass as GlassDensity reads it: the client draws a tint of the glass tone at the Sheet alpha.
    DskGlass windowDensityGlass() {
      const bool light = config().appearance.scheme == ColorScheme::Light;
      const glass::Material material = configWindowGlass(light);
      const float tone = light ? 1.0F : 0.0F;
      return {
          .liquid = material.level, .rim = material.rim, .lens = material.lens, .dense = material.dense,
          .clarity = material.clarity, .tint = {tone, tone, tone, material.tint},
      };
    }
  } // namespace

  void ViewDecoration::setDensityProbe(bool on) {
    if (on == m_densityProbe) {
      return;
    }
    m_densityProbe = on;
    m_blur.setBackdropSampling(on);
    if (!on) {
      m_density.reset();
    }
  }

  void ViewDecoration::updateShapeGlass(
      wlr_scene_tree* glassTree, wlr_scene_tree* captureGlassTree, wlr_surface* surface,
      const DskSurfaceManager::State* state, const wlr_box& surfaceBox
  ) {
    if (glassTree == nullptr || state == nullptr || state->shapes.empty()) {
      hideShapeGlass();
      return;
    }
    // The glass lies over the window's own content, never on the bare wallpaper the optimized blur caches.
    m_shapeGlass.setLive(true);
    SurfaceBlurOptions options;
    options.optimized = false;
    const DskSurfaceManager::ShapeMotion& shape = *state->shapes.front();
    m_shapeRole.reset();
    if (const auto role = readRoleGlass(shape)) {
      m_shapeRole = {.identity = shape.identity, .glass = *role};
    }
    m_shapeMoving = shape.settling();
    m_shapeInks.sync(
        m_shapeRole ? std::span<const RoleInks::Piece>(&*m_shapeRole, 1) : std::span<const RoleInks::Piece>(),
        windowInkRules()
    );
    const RoleInks* inks = m_shapeRole ? &m_shapeInks : nullptr;
    m_shapeStyle = drawDskShape(
        m_shapeGlass, *state, shape, glassTree, surface, surfaceBox, surfaceBox, options, m_shapeAlpha, inks
    );
    if (inks != nullptr) {
      m_shapeGlass.setBackdropSampling(m_shapeInks.followsBackdrop());
    }
    m_shapeShown = m_shapeGlass.active();
    if (captureGlassTree != nullptr) {
      // The window alone, as a capture shows it: no transition fade, and the live glass measures the density.
      m_captureShapeGlass.setLive(true);
      drawDskShape(m_captureShapeGlass, *state, shape, captureGlassTree, surface, surfaceBox, surfaceBox, options, 1.0F, inks);
      m_captureShapeGlass.setBackdropSampling(false);
    } else {
      m_captureShapeGlass.hide();
    }
    m_shapeDensity.retint(m_shapeStyle);
    applyShapeTint();
  }

  void ViewDecoration::applyShapeTint() {
    const auto& tint = m_shapeStyle.tint;
    const float amount = m_shapeDensity.amount(tint[3], m_shapeStyle.dense);
    m_shapeGlass.setTintMix({tint[0], tint[1], tint[2]}, amount);
    m_captureShapeGlass.setTintMix({tint[0], tint[1], tint[2]}, amount);
  }

  void ViewDecoration::hideShapeGlass() {
    m_shapeGlass.hide();
    m_captureShapeGlass.hide();
    m_shapeShown = false;
    m_shapeDensity.reset();
    m_shapeRole.reset();
    m_shapeInks.reset();
    m_shapeBackdrop.reset();
  }

  void ViewDecoration::applyShapeInk() {
    if (!m_shapeRole) {
      return;
    }
    const GlassLook look = roleLook(m_shapeRole->glass, m_shapeInks, m_shapeRole->identity);
    m_shapeGlass.setGlass(look);
    m_captureShapeGlass.setGlass(look);
  }

  void ViewDecoration::sendShapeInks(wlr_surface* surface, const DskSurfaceManager& dsk) {
    for (const RoleInks::Change& change : m_shapeInks.takeChanges()) {
      dsk.sendInk(surface, change.identity, change.ink, change.animate);
    }
  }

  bool ViewDecoration::tickShapeGlass(double nowMsec) {
    const bool inkMoved = m_shapeInks.tick(nowMsec);
    if (inkMoved) {
      applyShapeInk();
    }
    if (!m_shapeDensity.tick(nowMsec)) {
      return inkMoved;
    }
    applyShapeTint();
    return true;
  }

  int ViewDecoration::pollDensity(wlr_surface* surface, const DskSurfaceManager& dsk) {
    constexpr int kBackdropRecheckMs = 16;
    fx_backdrop_luminance sample{};
    if (m_shapeShown && m_shapeRole) {
      if (!m_shapeInks.followsBackdrop()) {
        return 0;
      }
      if (m_shapeGlass.pollBackdrop(&sample)) {
        m_shapeBackdrop = sample;
      }
      if (m_shapeBackdrop) {
        for (const float brightness : m_shapeBackdrop->samples) {
          m_shapeInks.addPatch(m_shapeRole->identity, brightness, 1.0F);
        }
      }
      int dueMs = 0;
      m_shapeInks.measure(m_shapeMoving, std::chrono::steady_clock::now(), dueMs);
      applyShapeInk();
      sendShapeInks(surface, dsk);
      const int pendingMs = m_shapeGlass.backdropPending() ? kBackdropRecheckMs : 0;
      return dueMs > 0 && pendingMs > 0 ? std::min(dueMs, pendingMs) : std::max(dueMs, pendingMs);
    }
    if (m_shapeShown) {
      if (m_shapeGlass.pollBackdrop(&sample)) {
        m_shapeDensity.sample(m_shapeStyle, sample.lower, sample.upper);
        applyShapeTint();
      }
      if (m_shapeDensity.measured()) {
        dsk.sendDensity(surface, m_shapeDensity.target());
      }
      return m_shapeGlass.backdropPending() ? kBackdropRecheckMs : 0;
    }
    if (!m_densityProbe) {
      return 0;
    }
    const DskGlass glass = windowDensityGlass();
    if (m_blur.pollBackdrop(&sample)) {
      m_density.sample(glass, sample.lower, sample.upper);
    } else {
      m_density.retint(glass);
    }
    if (m_density.measured()) {
      dsk.sendDensity(surface, m_density.target());
    }
    return m_blur.backdropPending() ? kBackdropRecheckMs : 0;
  }

  // Shadow
  void ViewDecoration::createShadow(wlr_scene_tree* frame) {
    m_shadowContainer = wlr_scene_tree_create(frame);
    wlr_scene_node_lower_to_bottom(&m_shadowContainer->node);
  }

  void ViewDecoration::setShadowCaptureExcluded(bool excluded) {
    if (m_shadowContainer != nullptr) {
      wlr_scene_node_set_capture_excluded(&m_shadowContainer->node, excluded);
    }
  }

  void ViewDecoration::poolShadow(wlr_scene_tree* frame, wlr_scene_tree* pool, int x, int y, bool enabled) {
    if (m_shadowContainer == nullptr) {
      return;
    }
    if (pool == nullptr) {
      if (!m_shadowPooled) {
        return;
      }
      wlr_scene_node_reparent(&m_shadowContainer->node, frame);
      wlr_scene_node_lower_to_bottom(&m_shadowContainer->node);
      wlr_scene_node_set_position(&m_shadowContainer->node, 0, 0);
      wlr_scene_node_set_enabled(&m_shadowContainer->node, true);
      m_shadowPooled = false;
      return;
    }
    wlr_scene_node_reparent(&m_shadowContainer->node, pool);
    wlr_scene_node_set_position(&m_shadowContainer->node, x, y);
    wlr_scene_node_set_enabled(&m_shadowContainer->node, enabled);
    m_shadowPooled = true;
  }

  void ViewDecoration::setShadowPosition(int x, int y) {
    if (m_shadowPooled) {
      wlr_scene_node_set_position(&m_shadowContainer->node, x, y);
    }
  }

  void ViewDecoration::setShadowEnabled(bool enabled) {
    if (m_shadowPooled) {
      wlr_scene_node_set_enabled(&m_shadowContainer->node, enabled);
    }
  }

  void ViewDecoration::updateShadow(
      int contentWidth, int contentHeight, int borderInset, int cornerRadius, int topExtension
  ) {
    if (m_shadowContainer == nullptr) {
      return;
    }
    m_shadow.update(m_shadowContainer, contentWidth, contentHeight, borderInset, cornerRadius, topExtension);
  }

  void ViewDecoration::hideShadow() { m_shadow.hide(); }

  void ViewDecoration::setAlpha(float decorationAlpha, float blurAlpha) {
    m_decorationAlpha = decorationAlpha;
    m_shadow.setAlpha(decorationAlpha * m_shadowFocusScale);
    m_blur.setAlpha(blurAlpha);
    m_shapeAlpha = blurAlpha;
  }

  void ViewDecoration::hideEffects() {
    m_blur.hide();
    hideShapeGlass();
    m_shadow.hide();
  }

} // namespace andromeda
