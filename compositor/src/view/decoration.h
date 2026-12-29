#pragma once

#include <optional>

#include "scene/border_rect.h"
#include "scene/dsk_glass.h"
#include "scene/role_inks.h"
#include "scene/surface_blur.h"
#include "scene/surface_shadow.h"
#include "settings/appearance_settings.h"

#include <array>
#include <utility>
#include <vector>

struct wlr_scene_border;
struct wlr_scene_tree;
struct wlr_surface;

namespace andromeda {

  struct ResolvedWindowRule;

  // Everything drawn around a view's surface: inner and outer border rings, blur behind the surface, and drop shadow.
  // The shadow container is a child of the view's frame, below its content; a tile's container is instead lent to the
  // workspace's tile shadow layer, so tiles never shadow each other. Holds no reference back to its View: per-view
  // state (content size, corner radius, fade alpha, focus) arrives as arguments.
  class ViewDecoration {
  public:
    // The single node resolves inner and outer colors from one shared curve.
    void ensureBorders(wlr_scene_tree* parent);
    // True while the ring exists and is showing. Fullscreen disables the tree
    // rather than destroying it, so existence alone does not answer this.
    [[nodiscard]] bool bordersVisible() const;
    [[nodiscard]] wlr_scene_tree* borderTree() const { return m_borderTree; }
    void setBordersEnabled(bool enabled);
    void updateBorderGeometry(int contentWidth, int contentHeight, int topExtension);
    // `alpha` premultiplies the border color so a fading view's ring fades with it.
    void setBorderColor(bool focused, float alpha);
    void setBorderRawColor(const std::array<float, 4>& baseColor, float alpha);
    // 1 for the focused window, 0 for another: the shadow follows it while [appearance.shadow] dim_unfocused is on.
    void setFocusLevel(float level);
    // Whether setFocusLevel changes what is on screen.
    [[nodiscard]] bool focusLevelShows() const;
    // [colors.border] with the last applied rule's overrides.
    [[nodiscard]] const ColorSettings::Border& borderColors() const { return m_borderColors; }
    // [appearance] border widths and corner_radius with the last applied rule's overrides.
    [[nodiscard]] int borderWidth() const { return m_borderWidth; }
    [[nodiscard]] int outerBorderWidth() const { return m_outerBorderWidth; }
    [[nodiscard]] int cornerRadius() const { return m_cornerRadius; }
    [[nodiscard]] int totalBorderWidth() const { return m_borderWidth + m_outerBorderWidth; }
    // Transparent margin a border effect paints into. True when it changed.
    bool setBorderPadding(int padding);
    [[nodiscard]] int borderPadding() const { return m_borderPadding; }
    // True when the drawn ring no longer matches the given content size, i.e. a
    // client commit changed geometry behind the layout's back.
    [[nodiscard]] bool borderGeometryStale(int contentWidth, int contentHeight, int topExtension) const;
    // Copy the border into a close-animation snapshot tree. `innerColor` is the straight colour the ring currently
    // shows and `opacity` the effective opacity it is drawn at.
    void snapshotBorders(
        wlr_scene_tree* snapshot, const std::array<float, 4>& innerColor, float opacity,
        std::vector<BorderSnapshot>& out
    ) const;
    // Take the rule's blur options, border colors, and decoration overrides. True when the ring geometry, corner
    // radius, or shadow switch changed, so the caller redraws them.
    bool applyRule(const ResolvedWindowRule& rule, bool cardFrame = false);

    // Blur
    [[nodiscard]] SurfaceBlurOptions blurOptions() const { return m_blurOptions; }
    [[nodiscard]] SurfaceBlurOptions popupBlurOptions() const { return m_popupBlurOptions; }
    // clientRegion: the client's blur region (ext-background-effect-v1), surface-local; it turns blur on unless a
    // rule sets blur, and the blur draws only inside it.
    void updateBlur(
        wlr_scene_tree* tree, wlr_surface* surface, const wlr_box& nodeBox, const wlr_box& geometry,
        fx_corner_radii corners, const wlr_box* clip, float surfaceOpacity, float blurAlpha,
        const pixman_region32_t* clientRegion = nullptr, bool frameClip = false
    );
    // Whether glass shows through the content at full opacity (updateBlur with surfaceOpacity 1) and is drawn apart
    // from it, so that fading both shows the glass through the window. joins: every output that shows the window can
    // draw both at once (wlr_scene_buffer_joins_glass).
    [[nodiscard]] bool glassApartFromContent(
        wlr_surface* surface, const wlr_box& geometry, const pixman_region32_t* clientRegion, bool joins
    ) const;
    void hideBlur();
    // Glass density for a window whose client draws its own tint and takes the density event (it has a dsk surface):
    // the backdrop is probed only while on.
    void setDensityProbe(bool on);
    // Sends `surface` a new density target when a backdrop sample moves it. Returns the recheck delay in ms, 0 idle.
    int pollDensity(wlr_surface* surface, const DskSurfaceManager& dsk);
    void setBlurLive(bool live) { m_blur.setLive(live); }
    // The client's dsk glass shape over its own content (its first dsk_shape_v1), drawn in `glassTree`: between the
    // sub-surfaces below the root surface (a video) and the surface, so it blurs them. surfaceBox: the root surface's
    // box in glassTree coordinates. Hidden when `state` declares no shape. The shape then owns the surface's density.
    // captureGlassTree, when set, is the same place in the window's capture scene, which gets a copy of the glass.
    void updateShapeGlass(
        wlr_scene_tree* glassTree, wlr_scene_tree* captureGlassTree, wlr_surface* surface,
        const DskSurfaceManager::State* state, const wlr_box& surfaceBox
    );
    void hideShapeGlass();
    // Tells the client the ink of its role glass, when it changed.
    void sendShapeInks(wlr_surface* surface, const DskSurfaceManager& dsk);
    // Advances the shape's density glide and its ink; true while one moves.
    bool tickShapeGlass(double nowMsec);
    [[nodiscard]] bool shapeGlassAnimating() const { return m_shapeDensity.animating() || m_shapeInks.animating(); }
    [[nodiscard]] bool shapeGlassShown() const { return m_shapeShown; }
    // A frozen copy of the shown shape glass in `parent` (a close snapshot).
    void copyShapeGlassInto(wlr_scene_tree* parent) const { m_shapeGlass.copyInto(parent); }

    // Shadow
    void createShadow(wlr_scene_tree* frame);
    // Lend the container to `pool` at the frame's position and visibility, or return it below the frame's content when
    // `pool` is null.
    void poolShadow(wlr_scene_tree* frame, wlr_scene_tree* pool, int x, int y, bool enabled);
    [[nodiscard]] bool shadowPooled() const { return m_shadowPooled; }
    // Only a pooled container needs these; under the frame it inherits both.
    void setShadowPosition(int x, int y);
    void setShadowEnabled(bool enabled);
    void updateShadow(int contentWidth, int contentHeight, int borderInset, int cornerRadius, int topExtension);
    void hideShadow();
    // A pooled shadow lies outside the window's tree, so the window's capture mark does not reach it.
    void setShadowCaptureExcluded(bool excluded);
    void setShadowAnimationSource(wlr_scene_node* source) { m_shadow.setAnimationSource(source); }
    // `inPool` places the copy under every window of `parent`, otherwise directly below `source`.
    [[nodiscard]] ShadowSnapshot snapshotShadow(wlr_scene_tree* parent, wlr_scene_node* source, bool inPool) const {
      return m_shadow.snapshot(parent, source, inPool);
    }
    [[nodiscard]] const wlr_scene_shadow* shadowNode() const { return m_shadow.node(); }

    // Shadows follow the full view opacity. Blur follows only transition
    // opacity, otherwise a window rule attenuates the backdrop twice. The shape glass takes it at its next update.
    void setAlpha(float decorationAlpha, float blurAlpha);
    // Both effects off, without touching the border ring (unmap path).
    void hideEffects();

  private:
    void setHairlineAlpha(float alpha);
    void applyShapeTint();
    void applyShapeInk();
    wlr_scene_tree* m_borderTree = nullptr;
    wlr_scene_border* m_border = nullptr;
    // A 1 px edge just inside the window's corner shape, so a black window keeps its outline on a dark backdrop.
    wlr_scene_rect* m_hairline = nullptr;
    ColorSettings::Border m_borderColors = colorSettings().border;
    int m_borderWidth = appearanceSettings().borderWidth;
    int m_outerBorderWidth = appearanceSettings().outerBorderWidth;
    int m_cornerRadius = appearanceSettings().cornerRadius;
    int m_borderPadding = 0;
    std::optional<bool> m_ruleShadow;
    SurfaceBlur m_blur;
    GlassDensity m_density;
    bool m_densityProbe = false;
    SurfaceBlur m_shapeGlass;
    SurfaceBlur m_captureShapeGlass;
    DskGlass m_shapeStyle;
    GlassDensity m_shapeDensity;
    std::optional<RoleInks::Piece> m_shapeRole;
    RoleInks m_shapeInks;
    // The last backdrop measured; a held ink flip counts it again when the content no longer changes.
    std::optional<fx_backdrop_luminance> m_shapeBackdrop;
    bool m_shapeMoving = false;
    bool m_shapeShown = false;
    // The window's transition alpha (setAlpha's blurAlpha), which the shape glass fades with.
    float m_shapeAlpha = 1.0F;
    // The rule's blur options, turned on by a client's own blur region.
    [[nodiscard]] SurfaceBlurOptions contentBlurOptions(const pixman_region32_t* clientRegion) const;
    SurfaceBlurOptions m_blurOptions;
    std::optional<bool> m_ruleBlur;
    SurfaceBlurOptions m_popupBlurOptions;
    SurfaceShadow m_shadow;
    // The active window is told apart by its shadow, not a border (macOS, Windows 11): inactive ones draw it lighter.
    float m_shadowFocusScale = 1.0F;
    float m_decorationAlpha = 1.0F;
    wlr_scene_tree* m_shadowContainer = nullptr;
    bool m_shadowPooled = false;
  };

} // namespace andromeda
