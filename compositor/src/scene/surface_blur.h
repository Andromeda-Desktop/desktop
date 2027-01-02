#pragma once

#include "protocols/glass_material.h"
#include "protocols/glass_role.h"
#include "util/scene_node_ref.h"

#include <pixman.h>
extern "C" {
#include "andromedafx/render/backdrop_probe.h"
#include <wlr/util/box.h>
}
#include <array>
#include <optional>
#include <vector>

struct fx_corner_radii;
struct wlr_box;
struct wlr_scene_buffer;
struct wlr_scene_blur;
struct wlr_scene_node;
struct wlr_scene_tree;
struct wlr_surface;

namespace andromeda {

  // How the flare of a negative corner grows its box, as corner_alpha.frag draws it: the two negative corners of a left
  // or right side flare along that side (vertically), any other negative corner along its top or bottom edge;
  // `across` turns each one. `partner` is the corner on the same left or right side.
  [[nodiscard]] constexpr bool flareGrowsHorizontally(int partner, bool across) noexcept {
    return (partner < 0) == across;
  }

  // The growth of a box by the flares of its corners (tl, tr, br, bl; negative = flare), in px.
  struct FlareInsets {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;

    bool operator==(const FlareInsets&) const = default;
  };
  [[nodiscard]] FlareInsets flareInsets(int tl, int tr, int br, int bl, bool across) noexcept;

  struct SurfaceBlurOptions {
    float ignoreAlpha = 0.0F;
    std::optional<bool> enabled;
    std::optional<bool> optimized;
    // Draws even over an opaque surface (a glass mask sits above the surface content).
    bool always = false;
  };

  // The glass material of compositor-drawn glass from the appearance glass settings. The tint
  // is the dark scheme's: the compositor draws no tint of its own.
  [[nodiscard]] glass::Material configGlass(glass::Kind kind);
  // The material of app windows and their overview cards.
  [[nodiscard]] glass::Material configWindowGlass();
  // `light`: the light curve, for window glass in the light scheme.
  [[nodiscard]] glass::Material configWindowGlass(bool light);

  // The role table's settings from the appearance settings.
  [[nodiscard]] glass::RoleSettings configRoleSettings();

  // How one piece of role glass looks now.
  struct GlassLook {
    glass::Recipe recipe;
    // 0 white ink to 1 black ink.
    float ink = 0.0F;

    bool operator==(const GlassLook&) const = default;
  };

  // True when the surface's opaque region does not cover surfaceBox, given in surface-local coordinates.
  [[nodiscard]] bool surfaceTransparent(wlr_surface* surface, const wlr_box& surfaceBox);

  // Owns the desired-state logic for one SceneFX backdrop-blur node, and is the only creator of blur nodes: it picks
  // cache or live blur. The node is a child of the owner's scene tree and is freed by scene-tree teardown or destroy()
  // (no destructor).
  class SurfaceBlur {
  public:
    // Creates/updates/disables the node to match config and surface state. nodeBox: content box in `parent` coordinates
    // (position + size of the node). surfaceBox: content box in surface-local coordinates (opaque-region test).
    // clipBox: optional visible subset in `parent` coordinates; nullptr = full nodeBox. surfaceOpacity: opacity applied
    // to the surface buffers, used only to decide whether an opaque client reveals the blur. maskSource: optional scene
    // buffer to use instead of finding the surface's regular scene buffer. clipRegion: optional exact blur area in
    // surface-local coordinates (a client blur region); the blur draws only inside it. surface may be null for glass with
    // no surface (options.always, no ignoreAlpha). occlusion: optionally skip covered pixels in parent coordinates
    // while keeping the original rounded shape and its specular/refraction coordinates.
    void update(
        wlr_scene_tree* parent, wlr_surface* surface, const wlr_box& nodeBox, const wlr_box& surfaceBox,
        fx_corner_radii corners, const wlr_box* clipBox = nullptr, const SurfaceBlurOptions& options = {},
        float surfaceOpacity = 1.0F, wlr_scene_buffer* maskSource = nullptr,
        const pixman_region32_t* clipRegion = nullptr, const pixman_region32_t* occlusion = nullptr
    );
    // Whether update() with these arguments draws glass.
    [[nodiscard]] bool wanted(
        const SurfaceBlurOptions& options, float surfaceOpacity, wlr_surface* surface, const wlr_box& surfaceBox
    ) const;
    // Whether the glass of update() with these options is the stored wallpaper blur, which the renderer draws together
    // with the window right over it (wlr_scene.c glass_joins_window): one alpha on both fades them as one picture.
    [[nodiscard]] bool joinsContent(const SurfaceBlurOptions& options) const;
    // Opacity of the blur effect itself. Keep this independent from surface
    // opacity so compositor opacity matches equivalent client alpha. For role glass, how much of it exists: lens, blur,
    // brightness curve and light grow with it from the bare backdrop, and setFade has no effect.
    void setAlpha(float alpha);
    // Role glass, which replaces liquid, clarity, rim, lens and tint mix; nullopt goes back to them. Its dark edge line
    // lies one px outside an exact or merged shape, so the clip box should leave that px around it.
    void setGlass(const std::optional<GlassLook>& look);
    // Rim refraction strength, 0 to 1 (dsk_surface_v1 liquid [0]).
    void setLiquid(float liquid);
    // How much lighter the blur is, 0 to 1 (glass::Material::clarity, dsk_surface_v1 blur [0]).
    void setClarity(float clarity);
    // Specular rim alone (frosted sheets): no refraction, no lighter blur.
    void setRim(float rim);
    // Liquid, clarity, rim and lens of a glass material.
    void setMaterial(const glass::Material& material);
    // Lens strength, 0 to 1 (dsk_surface_v1 liquid [2] since v9).
    void setLens(float lens);
    // The shape at sub-pixel precision (layout coords) when its clip box is that shape rounded outward; nullopt =
    // the clip box and corners. `rotation`: radians clockwise about the box centre; the clip box bounds the rotated shape.
    void setExactShape(const std::optional<wlr_fbox>& box, float radius, float rotation = 0.0F);
    // Role glass in the shape of update()'s maskSource, a distance map (wlr_scene_blur_set_shape); 0 = no map.
    void setMaskShape(float spread, float thickness);
    // What stands in front of the shaped glass (wlr_scene_blur_set_front). Applies to the node update() made.
    void setFront(wlr_scene_buffer* source, float strength);
    // The negative corner pair of one edge flares across that edge (wlr_scene_blur_set_flare_across).
    void setFlareAcross(bool across) { m_flareAcross = across; }
    // The whole pixels that hold `box` turned by `rotation` radians about its centre.
    static wlr_box rotatedBounds(const wlr_fbox& box, double rotation);
    // Shown px per surface px (a surface scale motion): the rim and band shrink with the surface's own border.
    void setContentScale(float scale);
    // Mixes the backdrop toward rgb by amount, 0 to 1 (glass density).
    void setTintMix(const std::array<float, 3>& rgb, float amount);
    // Shapes (parent tree coords, radius in the same px) drawn as one glass whose shapes join within `reach` px; the
    // clip box passed to update() must be their bounding box. Fewer than 2 shapes draw each shape alone.
    struct MergedShape {
      wlr_box box;
      wlr_fbox outline;
      float radius;
    };
    void setMerge(const std::vector<MergedShape>& shapes, int reach);
    // Fade of a surface, 0 to 1: it scales the blur size, so a fading surface defocuses its backdrop instead of
    // blending a blurred copy over the sharp one.
    void setFade(float fade);
    // Forces a live blur of everything below, overriding the optimized option, for a surface drawn over scene
    // content the cached background blur lacks.
    void setLive(bool live);
    // A fade-in blends from the cache's sharp source, not over the live backdrop (wlr_scene_blur_set_fade_from_source).
    void setFadeFromSource(bool enabled);
    // Samples the blurred backdrop on each render of the node (wlr_scene_blur_set_backdrop_sampling).
    void setBackdropSampling(bool enabled);
    // The backdrop probe: when the surface draws no glass (none asked, blur off, opaque), the node still samples the
    // backdrop's luminance and draws nothing.
    void setProbe(bool probe);
    // Never blocks: true with the sample's luminance when a sample finished since the last call.
    bool pollBackdrop(fx_backdrop_luminance* luminance);
    // Milliseconds after which to call it again; 0 when no sample is due.
    [[nodiscard]] int backdropPollMs() const;
    // Puts the blur above its siblings (it is created at the bottom, under the surface).
    void raiseToTop();
    // Moves the blur to `parent`, at its bottom, and off the place update() gave it by (dx, dy). Call after each update().
    void moveUnder(wlr_scene_tree* parent, int dx, int dy);
    // Null until the first update that shows the blur.
    [[nodiscard]] wlr_scene_node* sceneNode() const;
    // Disable the node (unmap path); update() re-enables.
    void hide();
    // Frees the node before its tree goes; update() makes a new one.
    void destroy();
    // A frozen copy of the shown blur at the bottom of `parent`, owned by that tree (a snapshot); null without one. It
    // has no mask source.
    wlr_scene_blur* copyInto(wlr_scene_tree* parent) const;
    // True while the blur node is shown.
    [[nodiscard]] bool active() const;

  private:
    void applyStrength();
    // Alpha, role look and strength: the three follow setAlpha together.
    void applyGlass();

    SceneNodeRef<wlr_scene_blur> m_node;
    bool m_masked = false;
    bool m_optimized = false;
    bool m_live = false;
    float m_alpha = 1.0F;
    std::optional<GlassLook> m_look;
    float m_liquid = 0.0F;
    float m_clarity = 0.0F;
    float m_rim = 0.0F;
    float m_lens = 0.0F;
    std::array<float, 3> m_tintRgb{};
    float m_tintAmount = 0.0F;
    float m_fade = 1.0F;
    bool m_backdropSampling = false;
    bool m_probe = false;
    bool m_fadeFromSource = false;
    std::vector<MergedShape> m_merge;
    int m_mergeReach = 0;
    std::optional<wlr_fbox> m_exact;
    float m_exactRadius = 0.0F;
    float m_exactRotation = 0.0F;
    float m_maskSpread = 0.0F;
    float m_maskThickness = 0.0F;
    bool m_flareAcross = false;
    float m_contentScale = 1.0F;
  };

} // namespace andromeda
