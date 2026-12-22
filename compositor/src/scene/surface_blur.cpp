#include "scene/surface_blur.h"

#include "config/config.h"
// clang-format off
#include <cmath> // IWYU pragma: keep
#include "wlr.h"
// clang-format on
#include <pixman.h>

namespace andromeda {

  FlareInsets flareInsets(int tl, int tr, int br, int bl, bool across) noexcept {
    FlareInsets g;
    const auto grow = [across](int radius, int partner, int& horizontal, int& vertical) {
      if (radius < 0) {
        int& side = flareGrowsHorizontally(partner, across) ? horizontal : vertical;
        side = std::max(side, -radius);
      }
    };
    grow(tl, bl, g.left, g.top);
    grow(tr, br, g.right, g.top);
    grow(br, tr, g.right, g.bottom);
    grow(bl, tl, g.left, g.bottom);
    return g;
  }

  namespace {
    // The area a flared node box of `width` x `height` draws, node-local: its body and one square per flare. The box
    // holds each flare in a band along a whole edge; the rest of that band is empty. False without flares.
    bool flareArea(fx_corner_radii c, bool across, int width, int height, pixman_region32_t* area) {
      const int tl = c.top_left;
      const int tr = c.top_right;
      const int br = c.bottom_right;
      const int bl = c.bottom_left;
      const FlareInsets g = flareInsets(tl, tr, br, bl, across);
      if (g == FlareInsets{}) {
        return false;
      }
      const int x0 = g.left;
      const int y0 = g.top;
      const int x1 = width - g.right;
      const int y1 = height - g.bottom;
      pixman_region32_init_rect(area, x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0));
      // A flare square beside corner (cx, cy) of the body: across its side (horizontal) or past its edge (vertical).
      const auto square = [&](int radius, int partner, int hx, int hy, int vx, int vy) {
        if (radius >= 0) {
          return;
        }
        const int r = -radius;
        const bool horizontal = flareGrowsHorizontally(partner, across);
        pixman_region32_union_rect(area, area, horizontal ? hx : vx, horizontal ? hy : vy, r, r);
      };
      square(tl, bl, x0 + tl, y0, x0, y0 + tl);
      square(tr, br, x1, y0, x1 + tr, y0 + tr);
      square(br, tr, x1, y1 + br, x1 + br, y1);
      square(bl, tl, x0 + bl, y1 + bl, x0, y1);
      return true;
    }

    wlr_scene_buffer* findSurfaceBuffer(wlr_scene_node& root, wlr_surface* surface) {
      struct Lookup {
        wlr_surface* surface;
        wlr_scene_buffer* buffer = nullptr;
      } lookup{surface};

      wlr_scene_node_for_each_buffer(
          &root,
          [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* data) {
            auto* lookup = static_cast<Lookup*>(data);
            if (lookup->buffer != nullptr) {
              return;
            }
            wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
            if (sceneSurface != nullptr && sceneSurface->surface == lookup->surface) {
              lookup->buffer = buffer;
            }
          },
          &lookup
      );
      return lookup.buffer;
    }

    // Below this much, glass is so close to the bare backdrop that it can cross into it without a double image.
    constexpr float kGlassCovers = 0.3F;

    float glassCoverage(float exists) {
      const float t = std::clamp(exists / kGlassCovers, 0.0F, 1.0F);
      return t * t * (3.0F - 2.0F * t);
    }

    fx_glass sceneGlass(const std::optional<GlassLook>& look, float exists) {
      if (!look) {
        return {};
      }
      const auto range = [](const glass::Range& r, float (&out)[4]) {
        out[0] = r.lo;
        out[1] = r.hi;
        out[2] = r.curve;
        out[3] = r.chroma;
      };
      fx_glass glass{};
      glass.on = true;
      range(look->recipe.white, glass.white);
      range(look->recipe.black, glass.black);
      glass.ink = look->ink;
      glass.appear = exists;
      glass.blur = look->recipe.blur;
      glass.bezel = look->recipe.bezel;
      glass.bend = look->recipe.bend;
      glass.rim = look->recipe.rim;
      glass.shadow = look->recipe.shadow;
      return glass;
    }

  } // namespace

  glass::RoleSettings configRoleSettings() {
    const Config::Appearance& a = config().appearance;
    const auto tint = [&a]() -> double {
      switch (static_cast<glass::Style>(a.glassStyle)) {
      case glass::Style::Clear: return 0.0;
      case glass::Style::Liquid: return std::max(0.0, 2.0 * (a.liquidTint - 0.5));
      case glass::Style::Tinted: return 0.5;
      case glass::Style::Frosted: return 0.5 + 0.5 * a.glass;
      }
      return 0.0;
    };
    // Each style's Blur slider at its default gives each role its own blur; Tinted shows no slider.
    const auto blur = [&a]() -> double {
      constexpr double kDefaultBlur = 0.1;
      switch (static_cast<glass::Style>(a.glassStyle)) {
      case glass::Style::Clear:
      case glass::Style::Liquid: return 0.5 + 0.5 * std::max(0.0, a.liquidBlur - kDefaultBlur) / (1.0 - kDefaultBlur);
      case glass::Style::Frosted: return 0.5 * a.frost;
      case glass::Style::Tinted: break;
      }
      return 0.5;
    };
    return {
        .tint = static_cast<float>(tint()),
        .blur = static_cast<float>(blur()),
        .lens = static_cast<float>(a.liquid),
        .edgeLight = a.edgeReflection,
        .reduceTransparency = a.reduceTransparency || !a.blur.enabled,
        .increaseContrast = a.increaseContrast,
    };
  }

  static glass::Settings configGlassSettings() {
    const Config::Appearance& a = config().appearance;
    return {
        .style = static_cast<glass::Style>(a.glassStyle),
        .tint = static_cast<float>(a.glass),
        .frost = static_cast<float>(a.frost),
        .edgeReflection = a.edgeReflection,
        .liquidTint = static_cast<float>(a.liquidTint),
        .liquidBlur = static_cast<float>(a.liquidBlur),
        .lens = static_cast<float>(a.liquid),
        .reduceTransparency = a.reduceTransparency,
    };
  }

  glass::Material configGlass(glass::Kind kind) { return glass::material(kind, configGlassSettings(), false); }

  glass::Material configGlass(glass::Kind kind, bool light) { return glass::material(kind, configGlassSettings(), light); }

  glass::Material configPopoverGlass() { return glass::popover(configGlassSettings(), false); }

  bool configGlassLight(glass::Kind kind) {
    return glass::tone(kind, configGlassSettings().style) == glass::Tone::Scheme
        && config().appearance.scheme == ColorScheme::Light;
  }

  glass::Material configWindowGlass() { return configWindowGlass(false); }

  glass::Material configWindowGlass(bool light) {
    return glass::material(glass::Kind::Sheet, glass::windowSettings(configGlassSettings()), light);
  }

  bool configWindowGlassLight() {
    return glass::tone(glass::Kind::Sheet, glass::windowSettings(configGlassSettings()).style) == glass::Tone::Scheme
        && config().appearance.scheme == ColorScheme::Light;
  }

  bool surfaceTransparent(wlr_surface* surface, const wlr_box& surfaceBox) {
    const pixman_box32_t box = {
        surfaceBox.x, surfaceBox.y, surfaceBox.x + surfaceBox.width, surfaceBox.y + surfaceBox.height
    };
    return pixman_region32_contains_rectangle(&surface->opaque_region, &box) != PIXMAN_REGION_IN;
  }

  void SurfaceBlur::setExactShape(const std::optional<wlr_fbox>& box, float radius, float rotation) {
    m_exact = box;
    m_exactRadius = radius;
    m_exactRotation = box.has_value() ? rotation : 0.0F;
  }

  wlr_box SurfaceBlur::rotatedBounds(const wlr_fbox& box, double rotation) {
    return wlr_scene_exact_shape_bounds(&box, rotation);
  }

  void SurfaceBlur::setMerge(const std::vector<MergedShape>& shapes, int reach) {
    m_merge = shapes;
    m_mergeReach = reach;
  }

  void SurfaceBlur::update(
      wlr_scene_tree* parent, wlr_surface* surface, const wlr_box& nodeBox, const wlr_box& surfaceBox,
      fx_corner_radii corners, const wlr_box* clipBox, const SurfaceBlurOptions& options, float surfaceOpacity,
      wlr_scene_buffer* maskSource, const pixman_region32_t* clipRegion, const pixman_region32_t* occlusion
  ) {
    const Config::Appearance::Blur& cfg = config().appearance.blur;
    wlr_box drawBox = nodeBox;
    if (clipBox != nullptr) {
      if (!wlr_box_intersection(&drawBox, &nodeBox, clipBox) || drawBox.width <= 0 || drawBox.height <= 0) {
        if (m_node != nullptr) {
          wlr_scene_node_set_enabled(&m_node->node, false);
        }
        return;
      }
    }
    if (occlusion != nullptr) {
      const pixman_box32_t bounds{drawBox.x, drawBox.y, drawBox.x + drawBox.width, drawBox.y + drawBox.height};
      if (pixman_region32_contains_rectangle(occlusion, &bounds) == PIXMAN_REGION_IN) {
        hide();
        return;
      }
    }
    // A compositor opacity below 1 makes even a client-declared opaque surface
    // reveal the backdrop, so it also requires a blur node. Its opacity does
    // not attenuate the blur itself: client-provided alpha does not either.
    // Without blur, role glass still draws its solid tone.
    const bool glass = (cfg.enabled || m_look) && options.enabled.value_or(false)
        && (options.always || surfaceOpacity < 1.0F || surfaceTransparent(surface, surfaceBox));
    const bool probeOnly = m_probe && !glass;
    const bool want = (glass || probeOnly) && drawBox.width > 0 && drawBox.height > 0;
    if (!want) {
      if (m_node != nullptr) {
        wlr_scene_node_set_enabled(&m_node->node, false);
      }
      return;
    }

    if (m_node != nullptr && m_masked != (options.ignoreAlpha > 0.0F)) {
      wlr_scene_node_destroy(&m_node->node);
      m_node = nullptr;
    }

    if (m_node == nullptr) {
      m_node = wlr_scene_blur_create(parent, drawBox.width, drawBox.height);
      if (m_node == nullptr) {
        return;
      }
      wlr_scene_node_lower_to_bottom(&m_node->node);
      m_masked = options.ignoreAlpha > 0.0F;
    }

    wlr_scene_buffer* currentMask = wlr_scene_blur_get_transparency_mask_source(m_node);
    if (maskSource != nullptr) {
      if (currentMask != maskSource) {
        wlr_scene_blur_set_transparency_mask_source(m_node, maskSource);
      }
    } else if (currentMask == nullptr && options.ignoreAlpha > 0.0F) {
      // Only the alpha test reads the mask (fx_pass.c), and a buffer masks one blur node at a time: two nodes of one
      // surface (bar islands) would take it from each other on every update, each take a repaint.
      if (wlr_scene_buffer* mask = findSurfaceBuffer(parent->node, surface)) {
        wlr_scene_blur_set_transparency_mask_source(m_node, mask);
      }
    }

    if (m_node->ignore_alpha != options.ignoreAlpha) {
      wlr_scene_blur_set_ignore_alpha(m_node, options.ignoreAlpha);
    }

    m_optimized = options.optimized.value_or(cfg.optimized);
    wlr_scene_blur_set_should_only_blur_bottom_layer(m_node, m_optimized && !m_live);
    // Live glass samples the cached wallpaper blur in frames where only the wallpaper lies under it.
    wlr_scene_blur_set_adaptive(m_node, !m_optimized && !m_live);

    wlr_scene_node_set_enabled(&m_node->node, true);
    wlr_scene_node_set_position(&m_node->node, drawBox.x, drawBox.y);
    if (m_node->width != drawBox.width || m_node->height != drawBox.height) {
      wlr_scene_blur_set_size(m_node, drawBox.width, drawBox.height);
    }
    if (!fx_corner_radii_eq(m_node->corners, corners)) {
      wlr_scene_blur_set_corner_radii(m_node, corners);
    }
    wlr_scene_blur_set_flare_across(m_node, m_flareAcross);
    wlr_scene_blur_set_liquid(m_node, m_liquid);
    wlr_scene_blur_set_rim(m_node, m_rim);
    wlr_scene_blur_set_content_scale(m_node, m_contentScale);
    wlr_scene_blur_set_lens(m_node, m_lens);
    wlr_scene_blur_set_tint_mix(m_node, m_tintRgb.data(), m_tintAmount);
    wlr_scene_blur_set_backdrop_sampling(m_node, m_backdropSampling);
    wlr_scene_blur_set_probe_only(m_node, probeOnly);
    wlr_scene_blur_set_fade_from_source(m_node, m_fadeFromSource);
    applyGlass();
    // The rim follows the client's blur region (the drawn shape), not the node box: a panel surface is larger than
    // its sheet. The radius is where the staircase first reaches the full width (a rectangle, e.g. a settings
    // sidebar: 0; the launcher pill: half its height).
    wlr_scene_blur_merge merge{};
    if (m_merge.size() >= 2) {
      merge.count = static_cast<int>(std::min<std::size_t>(m_merge.size(), 4));
      merge.reach = m_mergeReach;
      for (int i = 0; i < merge.count; ++i) {
        const MergedShape& shape = m_merge[static_cast<std::size_t>(i)];
        merge.boxes[i] = shape.outline;
        merge.boxes[i].x -= drawBox.x;
        merge.boxes[i].y -= drawBox.y;
        merge.radii[i] = shape.radius;
      }
    }
    wlr_scene_blur_set_liquid_merge(m_node, &merge);
    if (clipRegion != nullptr && pixman_region32_not_empty(clipRegion)) {
      const pixman_box32_t* e = pixman_region32_extents(clipRegion);
      const wlr_box shape{e->x1 + nodeBox.x - drawBox.x, e->y1 + nodeBox.y - drawBox.y, e->x2 - e->x1, e->y2 - e->y1};
      int count = 0;
      const pixman_box32_t* rects = pixman_region32_rectangles(clipRegion, &count);
      int radius = std::min(shape.width, shape.height) / 2;
      for (int i = 0; i < count; ++i) {
        if (rects[i].x1 == e->x1 && rects[i].x2 == e->x2) {
          const int offset = rects[i].y1 - e->y1;
          radius = std::min(radius, offset > 0 ? offset + 1 : 0);
          break;
        }
      }
      wlr_scene_blur_set_liquid_shape(m_node, &shape, radius);
    } else if (m_exact.has_value() && m_merge.size() < 2) {
      const wlr_fbox shape{m_exact->x - drawBox.x, m_exact->y - drawBox.y, m_exact->width, m_exact->height};
      wlr_scene_blur_set_liquid_shape_exact(m_node, &shape, m_exactRadius, m_exactRotation);
    } else {
      wlr_scene_blur_set_liquid_shape(m_node, nullptr, 0);
    }
    wlr_scene_buffer* shapeSource = wlr_scene_blur_get_transparency_mask_source(m_node);
    const pixman_region32_t* shape =
        shapeSource != nullptr ? wlr_scene_node_get_clip_region(&shapeSource->node) : nullptr;
    pixman_region32_t clip;
    pixman_region32_init(&clip);
    if (shape != nullptr) {
      pixman_region32_copy(&clip, shape);
      int sourceX = 0;
      int sourceY = 0;
      int blurX = 0;
      int blurY = 0;
      wlr_scene_node_coords(&shapeSource->node, &sourceX, &sourceY);
      wlr_scene_node_coords(&m_node->node, &blurX, &blurY);
      pixman_region32_translate(&clip, sourceX - blurX, sourceY - blurY);
    }
    if (clipRegion != nullptr) {
      pixman_region32_t region;
      pixman_region32_init(&region);
      pixman_region32_copy(&region, clipRegion);
      pixman_region32_translate(&region, nodeBox.x - drawBox.x, nodeBox.y - drawBox.y);
      if (shape != nullptr) {
        pixman_region32_intersect(&clip, &clip, &region);
      } else {
        pixman_region32_copy(&clip, &region);
      }
      pixman_region32_fini(&region);
    }
    pixman_region32_t flared;
    const bool flares = flareArea(corners, m_flareAcross, drawBox.width, drawBox.height, &flared);
    if (flares) {
      if (shape != nullptr || clipRegion != nullptr) {
        pixman_region32_intersect(&clip, &clip, &flared);
      } else {
        pixman_region32_copy(&clip, &flared);
      }
      pixman_region32_fini(&flared);
    }
    const bool clipped = shape != nullptr || clipRegion != nullptr || flares;
    if (occlusion != nullptr && pixman_region32_not_empty(occlusion)) {
      if (!clipped) {
        pixman_region32_union_rect(&clip, &clip, 0, 0, drawBox.width, drawBox.height);
      }
      pixman_region32_t covered;
      pixman_region32_init(&covered);
      pixman_region32_copy(&covered, occlusion);
      pixman_region32_translate(&covered, -drawBox.x, -drawBox.y);
      pixman_region32_subtract(&clip, &clip, &covered);
      pixman_region32_fini(&covered);
      if (!pixman_region32_not_empty(&clip)) {
        wlr_scene_node_set_enabled(&m_node->node, false);
      }
      wlr_scene_node_set_clip_region(&m_node->node, &clip);
    } else {
      wlr_scene_node_set_clip_region(&m_node->node, clipped ? &clip : nullptr);
    }
    pixman_region32_fini(&clip);
  }

  void SurfaceBlur::setBackdropSampling(bool enabled) {
    m_backdropSampling = enabled;
    if (m_node != nullptr) {
      wlr_scene_blur_set_backdrop_sampling(m_node, enabled);
    }
  }

  void SurfaceBlur::setProbe(bool probe) { m_probe = probe; }

  void SurfaceBlur::setFadeFromSource(bool enabled) {
    m_fadeFromSource = enabled;
    if (m_node != nullptr) {
      wlr_scene_blur_set_fade_from_source(m_node, enabled);
    }
  }

  bool SurfaceBlur::pollBackdrop(fx_backdrop_luminance* luminance) {
    return m_node != nullptr && wlr_scene_blur_poll_backdrop(m_node, luminance);
  }

  bool SurfaceBlur::backdropPending() const { return m_node != nullptr && wlr_scene_blur_backdrop_pending(m_node); }

  void SurfaceBlur::setAlpha(float alpha) {
    if (m_alpha == alpha) {
      return;
    }
    m_alpha = alpha;
    if (m_node != nullptr) {
      applyGlass();
    }
  }

  void SurfaceBlur::applyGlass() {
    const float alpha = m_look ? glassCoverage(m_alpha) : m_alpha;
    if (m_node->alpha != alpha) {
      wlr_scene_blur_set_alpha(m_node, alpha);
    }
    const fx_glass glass = sceneGlass(m_look, std::clamp(m_alpha, 0.0F, 1.0F));
    wlr_scene_blur_set_glass(m_node, &glass);
    applyStrength();
  }

  void SurfaceBlur::setGlass(const std::optional<GlassLook>& look) {
    if (m_look == look) {
      return;
    }
    m_look = look;
    if (m_node != nullptr) {
      applyGlass();
    }
  }

  void SurfaceBlur::setLiquid(float liquid) {
    if (m_liquid == liquid) {
      return;
    }
    m_liquid = liquid;
    if (m_node != nullptr) {
      wlr_scene_blur_set_liquid(m_node, liquid);
      applyStrength();
    }
  }

  void SurfaceBlur::setClarity(float clarity) {
    if (m_clarity == clarity) {
      return;
    }
    m_clarity = clarity;
    if (m_node != nullptr) {
      applyStrength();
    }
  }

  void SurfaceBlur::applyStrength() {
    if (m_look) {
      // The recipe holds the blur's size. The eye reads it on a log scale, so it grows with the square.
      const float exists = std::clamp(m_alpha, 0.0F, 1.0F);
      wlr_scene_blur_set_strength(m_node, exists * exists);
      wlr_scene_blur_set_full_strength(m_node, 1.0F);
      return;
    }
    float strength = glass::blurStrength(m_clarity);
    if (m_liquid > 0.0F && strength < 0.55F) {
      const auto& blur = config().appearance.blur;
      if (blur.radius > 0 && blur.passes > 0) {
        // The first downsample needs an integer reach strictly larger than the kernel radius.
        const float first = static_cast<float>(blur.radius + 1) / static_cast<float>(blur.radius << (blur.passes + 1));
        const float blend = std::clamp((strength - 0.2F) / 0.35F, 0.0F, 1.0F);
        strength = std::min(strength, std::max(first, std::lerp(strength * strength, strength, blend)));
      }
    }
    wlr_scene_blur_set_strength(m_node, strength * m_fade);
    wlr_scene_blur_set_full_strength(m_node, strength);
  }

  void SurfaceBlur::setContentScale(float scale) {
    m_contentScale = scale;
    if (m_node != nullptr) {
      wlr_scene_blur_set_content_scale(m_node, scale);
    }
  }

  void SurfaceBlur::setRim(float rim) {
    m_rim = rim;
    if (m_node != nullptr) {
      wlr_scene_blur_set_rim(m_node, rim);
    }
  }

  void SurfaceBlur::setMaterial(const glass::Material& material) {
    setLiquid(material.level);
    setClarity(material.clarity);
    setRim(material.rim);
    setLens(material.lens);
  }

  void SurfaceBlur::setLens(float lens) {
    m_lens = lens;
    if (m_node != nullptr) {
      wlr_scene_blur_set_lens(m_node, lens);
    }
  }

  void SurfaceBlur::setTintMix(const std::array<float, 3>& rgb, float amount) {
    m_tintRgb = rgb;
    m_tintAmount = amount;
    if (m_node != nullptr) {
      wlr_scene_blur_set_tint_mix(m_node, rgb.data(), amount);
    }
  }

  void SurfaceBlur::setFade(float fade) {
    m_fade = fade;
    if (m_node != nullptr && !m_look) {
      wlr_scene_blur_set_strength(m_node, m_node->full_strength * fade);
    }
  }

  void SurfaceBlur::setLive(bool live) {
    m_live = live;
    if (m_node != nullptr) {
      wlr_scene_blur_set_should_only_blur_bottom_layer(m_node, m_optimized && !m_live);
      wlr_scene_blur_set_adaptive(m_node, !m_optimized && !m_live);
    }
  }

  void SurfaceBlur::hide() {
    if (m_node != nullptr) {
      wlr_scene_node_set_enabled(&m_node->node, false);
    }
  }

  void SurfaceBlur::destroy() {
    if (m_node != nullptr) {
      wlr_scene_node_destroy(&m_node->node);
      m_node = nullptr;
    }
  }

  void SurfaceBlur::copyInto(wlr_scene_tree* parent) const {
    if (!active()) {
      return;
    }
    wlr_scene_blur* copy = wlr_scene_blur_create(parent, m_node->width, m_node->height);
    if (copy == nullptr) {
      return;
    }
    wlr_scene_node_lower_to_bottom(&copy->node);
    wlr_scene_blur_set_corner_radii(copy, m_node->corners);
    wlr_scene_blur_set_flare_across(copy, m_node->flare_across);
    wlr_scene_blur_set_alpha(copy, m_node->alpha);
    wlr_scene_blur_set_should_only_blur_bottom_layer(copy, m_node->should_only_blur_bottom_layer);
    wlr_scene_blur_set_adaptive(copy, m_node->adaptive);
    wlr_scene_blur_set_clipped_region(copy, m_node->clipped_region);
    wlr_scene_blur_set_glass(copy, &m_node->glass);
    wlr_scene_blur_set_liquid(copy, m_node->liquid);
    wlr_scene_blur_set_rim(copy, m_node->rim);
    wlr_scene_blur_set_lens(copy, m_node->lens);
    wlr_scene_blur_set_tint_mix(copy, m_node->tint_mix, m_node->tint_mix[3]);
    wlr_scene_blur_set_liquid_shape(
        copy, wlr_box_empty(&m_node->liquid_box) ? nullptr : &m_node->liquid_box,
        static_cast<int>(m_node->liquid_radius)
    );
    if (m_node->liquid_exact.width > 0.0) {
      wlr_scene_blur_set_liquid_shape_exact(copy, &m_node->liquid_exact, m_node->liquid_radius, m_node->liquid_rotation);
    }
    wlr_scene_blur_set_content_scale(copy, m_node->content_scale);
    wlr_scene_blur_set_liquid_merge(copy, &m_node->liquid_merge);
    wlr_scene_blur_set_strength(copy, m_node->strength);
    wlr_scene_node_set_position(&copy->node, m_node->node.x, m_node->node.y);
  }

  bool SurfaceBlur::active() const { return m_node != nullptr && m_node->node.enabled; }

  wlr_scene_node* SurfaceBlur::sceneNode() const { return m_node != nullptr ? &m_node->node : nullptr; }

  void SurfaceBlur::raiseToTop() {
    if (m_node != nullptr) {
      wlr_scene_node_raise_to_top(&m_node->node);
    }
  }

} // namespace andromeda
