#include "layer/layer_surface.h"
#include "scene/surface_shape.h"
#include "scene/rounded_glass_coverage.h"

#include "server/background_effect.h"

#include "scene/effect_draw.h"
#include "scene/effect_registry.h"
extern "C" {
#include <andromedafx/render/effect.h>
}

#include <algorithm>

#include "config/resolve.h"
#include "design_tokens.h"
#include "core/dirty.h"
#include "core/log.h"
#include "input/seat.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/border_rect.h"
#include "server/dsk_surface.h"
#include "server/server.h"
#include "view/popup.h"
#include "workspace/workspace.h"
#include "wlr.h"

#include <algorithm>
#include <functional>
#include <array>
#include <cmath>
#include <vector>
#include <optional>
#include <cstdlib>

namespace andromeda {

  namespace {

    // A spring overshoot above 1 would upscale the buffer and flip its whole-pixel position and size for the frames it
    // takes to settle, so the shown scale stops at the buffer's own size.
    // A spring tail that shrinks the surface by less than half a pixel shows as 1: resampling at 0.999 would smear
    // 1 px lines (the sheet hairline) until the spring settles.
    double shownScale(const SurfaceMotion& motion, const wlr_surface* surface) {
      const double scale = std::clamp(motion.value(SurfaceMotion::Property::Scale)[0], 0.01, 1.0);
      const double extent = std::max(surface->current.width, surface->current.height);
      return (1.0 - scale) * extent < 0.5 ? 1.0 : scale;
    }

    // Scale and Translate together scale about an anchor (PanelManager::detachedScaleShift). A shown scale clamped
    // from the spring's value keeps that anchor: the translate shrinks with it, or its overshoot moves the surface.
    std::array<double, 2> shownTranslate(const SurfaceMotion& motion, double shownScale) {
      const double scale = motion.value(SurfaceMotion::Property::Scale)[0];
      const auto& translate = motion.value(SurfaceMotion::Property::Translate);
      const double keep = scale == shownScale ? 1.0 : (1.0 - shownScale) / (1.0 - scale);
      return {translate[0] * keep, translate[1] * keep};
    }

    // The blur's corner is this much rounder than the shape: an integer or staircase radius can come out smaller than
    // the client's anti-aliased curve, and the blurred backdrop then shows past it as bright dots on the corners.
    constexpr int kBlurCornerSlack = 1;

    // Level 0..1 grows the float plane (e2) from nothing at constant blur; 1..2 blends float into over (e3).
    ShadowStyle elevationStyle(double level) {
      const Tokens::Elevation& from = Tokens::elevationE2;
      const Tokens::Elevation& to = Tokens::elevationE3;
      const auto mix = [](double a, double b, double t) { return a + (b - a) * t; };
      const auto round = [](double v) { return static_cast<int>(std::lround(v)); };
      const double up = std::clamp(level - 1.0, 0.0, 1.0);
      const double base = std::min(level, 1.0);
      const auto opacity = [&](double a, double b) { return static_cast<float>(mix(a * base, b, up)); };
      return ShadowStyle{
          .softness = round(mix(from.keyBlur, to.keyBlur, up)),
          .offsetX = 0,
          .offsetY = round(mix(from.keyY * base, to.keyY, up)),
          .opacity = {.light = opacity(from.keyLight, to.keyLight), .dark = opacity(from.keyDark, to.keyDark)},
          .contactSoftness = round(mix(from.contactBlur, to.contactBlur, up)),
          .contactOffsetY = round(mix(from.contactY * base, to.contactY, up)),
          .contactOpacity = {.light = opacity(from.contactLight, to.contactLight),
                             .dark = opacity(from.contactDark, to.contactDark)},
      };
    }

    struct RoundedShape {
      wlr_box box;
      int radius;
      // A body with concave flares of `flare` px along its `joinEdge` (1 top, 2 right, 3 bottom, 4 left): an attached
      // panel, an edge dock. The box includes the flares.
      int joinEdge = 0;
      int flare = 0;
      // The client's shape at sub-pixel precision (surface-local), for a plain rounded shape; `box` holds it rounded.
      std::optional<wlr_fbox> exact{};
      double exactRadius = 0.0;
      // Radians clockwise about the centre of `exact`, which stays unrotated; `box` holds the rotated bounds.
      double rotation = 0.0;
      // dsk corners: top-left, top-right, bottom-right, bottom-left px; negative = a flare outside the clip, which `box`
      // includes. Replaces radius, joinEdge and flare.
      std::optional<std::array<int, 4>> corners{};
      // The flares of `corners` run across their edge (join c).
      bool flareAcross = false;
    };

    // Grows `box` (the clip) by the flares of `corners` (flareInsets).
    wlr_box flaredBox(wlr_box box, const std::array<int, 4>& corners, bool across) {
      const auto [tl, tr, br, bl] = corners;
      const FlareInsets g = flareInsets(tl, tr, br, bl, across);
      return wlr_box{box.x - g.left, box.y - g.top, box.width + g.left + g.right, box.height + g.top + g.bottom};
    }

    // One rounded rectangle sent as a pixel staircase (one band per row inside the curve, e.g.
    // Surface::tessellateRoundedRect; rects in band order) -> its box and corner radius; or such a rectangle whose top
    // or bottom corners flare outward (Surface::tessellateShape of an attached panel). Holes, an asymmetric band or
    // any other shape -> nullopt.
    std::optional<RoundedShape> roundedShapeOf(const std::vector<pixman_box32_t>& rects) {
      pixman_box32_t e = rects.front();
      for (const pixman_box32_t& r : rects) {
        e = {std::min(e.x1, r.x1), std::min(e.y1, r.y1), std::max(e.x2, r.x2), std::max(e.y2, r.y2)};
      }
      const int width = e.x2 - e.x1;
      const int height = e.y2 - e.y1;
      const int middle = (e.y1 + e.y2) / 2;
      int body = -1;
      for (std::size_t i = 0; i < rects.size(); ++i) {
        const pixman_box32_t& r = rects[i];
        const bool sameBand = i > 0 && rects[i - 1].y1 == r.y1;
        const bool gap = i > 0 && rects[i - 1].y2 != r.y1;
        const int left = r.x1 - e.x1;
        if (sameBand || gap || std::abs(left - (e.x2 - r.x2)) > 1) {
          return std::nullopt;
        }
        if (r.y1 <= middle && middle < r.y2) {
          body = left;
        }
      }
      // The body inset from the box: 0 for a plain rounded rectangle, the flare size for a joined one.
      const auto inset = [&e](const pixman_box32_t& r) { return r.x1 - e.x1; };
      RoundedShape shape{{e.x1, e.y1, width, height}, 0};
      std::vector<pixman_box32_t> order = rects;
      if (body > 0) {
        if (inset(rects.front()) == 0) {
          shape.joinEdge = 1;
          // The rounded corners are at the far edge: measure them from there.
          std::ranges::reverse(order);
        } else if (inset(rects.back()) != 0) {
          return std::nullopt;
        } else {
          shape.joinEdge = 3;
        }
        shape.flare = body;
      }
      // The last row of a corner band reaches the body width; pixman merges it into the straight band next to it.
      const int edgeY = order.front().y1 == e.y1 ? e.y1 : e.y2;
      for (const pixman_box32_t& r : order) {
        if (inset(r) == body) {
          const int offset = edgeY == e.y1 ? r.y1 - e.y1 : e.y2 - r.y2;
          shape.radius = offset > 0 ? offset + 1 : 0;
          return shape;
        }
      }
      // No full-width band: a capsule, the curve spans the whole short side.
      shape.radius = std::min(width, height) / 2;
      return shape;
    }

    int boxGap(const wlr_box& a, const wlr_box& b) {
      const int dx = std::max({0, b.x - (a.x + a.width), a.x - (b.x + b.width)});
      const int dy = std::max({0, b.y - (a.y + a.height), a.y - (b.y + b.height)});
      return static_cast<int>(std::lround(std::hypot(dx, dy)));
    }

    // Groups liquid shapes that `same` pairs and that lie within `reach` px of a group member, at most 4 per group, in
    // shape order. merges[leader] lists its group (2 or more); mergedInto maps each other member to its leader.
    void groupMergedShapes(
        const std::vector<RoundedShape>& shapes, const std::vector<wlr_box>& clips, double scale, int reach,
        const std::function<bool(std::size_t, std::size_t)>& same,
        std::vector<std::vector<SurfaceBlur::MergedShape>>& merges, std::vector<std::optional<std::size_t>>& mergedInto
    ) {
      merges.assign(shapes.size(), {});
      mergedInto.resize(shapes.size());
      for (std::size_t lead = 0; lead < shapes.size(); ++lead) {
        if (mergedInto[lead] || shapes[lead].flare > 0 || shapes[lead].corners) {
          continue;
        }
        std::vector<std::size_t> group{lead};
        for (std::size_t next = 0; next < group.size() && group.size() < 4; ++next) {
          for (std::size_t other = lead + 1; other < shapes.size() && group.size() < 4; ++other) {
            if (!mergedInto[other] && shapes[other].flare == 0 && !shapes[other].corners && std::ranges::find(group, other) == group.end()
                && same(lead, other) && boxGap(clips[group[next]], clips[other]) < reach) {
              group.push_back(other);
              mergedInto[other] = lead;
            }
          }
        }
        if (group.size() < 2) {
          continue;
        }
        for (const std::size_t member : group) {
          const auto& shape = shapes[member];
          const auto& box = clips[member];
          const wlr_fbox outline = shape.exact.value_or(wlr_fbox{
              double(box.x), double(box.y), double(box.width), double(box.height)
          });
          const double radius = shape.exact ? shape.exactRadius : shape.radius;
          merges[lead].push_back({box, outline, static_cast<float>(radius * scale)});
        }
      }
    }

    fx_corner_radii shapeCorners(const RoundedShape& shape, double scale, int slack) {
      if (shape.rotation != 0.0 || (shape.exact && shape.exactRadius > 0.0)) {
        return corner_radii_all(0);
      }
      if (shape.corners) {
        const auto corner = [scale, slack](int r) {
          const int scaled = static_cast<int>(std::lround(std::abs(r) * scale));
          return static_cast<int16_t>(std::min(r < 0 ? -scaled : scaled + slack, static_cast<int>(CORNER_RADIUS_MAX)));
        };
        const auto [tl, tr, br, bl] = *shape.corners;
        return fx_corner_radii{corner(tl), corner(tr), corner(br), corner(bl)};
      }
      const int radius = static_cast<int>(std::lround(shape.radius * scale)) + slack;
      return shape.flare > 0
          ? corner_radii_joined(radius, shape.joinEdge, static_cast<int>(std::lround(shape.flare * scale)))
          : corner_radii_all(radius);
    }

    // A body that flares along its left or right edge (an attached panel of a vertical bar) is a top or bottom
    // joined shape turned 90 degrees: parse the transposed region, then turn the result back.
    std::optional<RoundedShape> sideJoinedShapeOf(const std::vector<pixman_box32_t>& rects) {
      std::vector<pixman_box32_t> swapped;
      swapped.reserve(rects.size());
      for (const pixman_box32_t& r : rects) {
        swapped.push_back({r.y1, r.x1, r.y2, r.x2});
      }
      pixman_region32_t transposed;
      pixman_region32_init_rects(&transposed, swapped.data(), static_cast<int>(swapped.size()));
      int count = 0;
      const pixman_box32_t* bands = pixman_region32_rectangles(&transposed, &count);
      std::optional<RoundedShape> shape;
      if (count > 0) {
        shape = roundedShapeOf(std::vector<pixman_box32_t>(bands, bands + count));
      }
      pixman_region32_fini(&transposed);
      if (!shape || shape->flare == 0) {
        return std::nullopt;
      }
      shape->box = {shape->box.y, shape->box.x, shape->box.height, shape->box.width};
      shape->joinEdge = shape->joinEdge == 1 ? 4 : 2;
      return shape;
    }

    // A client blur region made of rounded rectangles (a bar sends all its islands in one region) -> one shape each,
    // so every blur gets the shader's anti-aliased edge instead of the staircase. The rects of a group that is no
    // rounded rectangle (overlapping cards) go to `rest`.
    std::vector<RoundedShape> roundedShapesOf(const pixman_region32_t* region, pixman_region32_t* rest) {
      int count = 0;
      const pixman_box32_t* rects = pixman_region32_rectangles(region, &count);
      // Rects that touch across adjacent bands belong to one shape.
      std::vector<int> parent(static_cast<std::size_t>(count));
      for (int i = 0; i < count; ++i) {
        parent[static_cast<std::size_t>(i)] = i;
      }
      const auto root = [&parent](int i) {
        while (parent[static_cast<std::size_t>(i)] != i) {
          i = parent[static_cast<std::size_t>(i)];
        }
        return i;
      };
      for (int i = 0; i < count; ++i) {
        for (int j = i - 1; j >= 0 && rects[j].y2 >= rects[i].y1; --j) {
          if (rects[j].y2 == rects[i].y1 && rects[j].x1 < rects[i].x2 && rects[i].x1 < rects[j].x2) {
            parent[static_cast<std::size_t>(root(i))] = root(j);
          }
        }
      }
      std::vector<int> roots;
      std::vector<std::vector<pixman_box32_t>> groups;
      for (int i = 0; i < count; ++i) {
        const int r = root(i);
        auto it = std::ranges::find(roots, r);
        if (it == roots.end()) {
          roots.push_back(r);
          groups.emplace_back();
          it = roots.end() - 1;
        }
        groups[static_cast<std::size_t>(it - roots.begin())].push_back(rects[i]);
      }
      std::vector<RoundedShape> shapes;
      for (const auto& group : groups) {
        auto shape = roundedShapeOf(group);
        if (!shape) {
          shape = sideJoinedShapeOf(group);
        }
        if (!shape) {
          for (const pixman_box32_t& r : group) {
            pixman_region32_union_rect(rest, rest, r.x1, r.y1, r.x2 - r.x1, r.y2 - r.y1);
          }
          continue;
        }
        shapes.push_back(*shape);
      }
      return shapes;
    }
    constexpr Logger kLog("layer");

    // Unknown values fall back to the top layer, matching Output::layerTree.
    LayerShellLayer layerOf(uint32_t layer) {
      switch (layer) {
      case ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND:
        return LayerShellLayer::Background;
      case ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM:
        return LayerShellLayer::Bottom;
      case ZWLR_LAYER_SHELL_V1_LAYER_TOP:
        return LayerShellLayer::Top;
      case ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY:
        return LayerShellLayer::Overlay;
      default:
        return LayerShellLayer::Top;
      }
    }

    // dsk_shape_v1 opacity (v18) scales the shape's glass, fill and shadow; an older client's shape opacity is ignored.
    double shapeOpacity(const DskSurfaceManager::State& state, const SurfaceMotion& shape) {
      return state.version >= 18 ? std::clamp(shape.value(SurfaceMotion::Property::Opacity)[0], 0.0, 1.0) : 1.0;
    }

  } // namespace

  LayerSurface* LayerSurface::fromSurface(wlr_surface* surface) {
    wlr_surface* walk = surface;
    while (walk != nullptr) {
      walk = wlr_surface_get_root_surface(walk);
      if (wlr_layer_surface_v1* layer = wlr_layer_surface_v1_try_from_wlr_surface(walk)) {
        return static_cast<LayerSurface*>(layer->data);
      }
      if (wlr_xdg_popup* popup = wlr_xdg_popup_try_from_wlr_surface(walk)) {
        walk = popup->parent;
        continue;
      }
      break;
    }
    return nullptr;
  }

  LayerSurface::LayerSurface(Server& server, wlr_layer_surface_v1* layerSurface)
      : SceneNode(SceneNodeKind::LayerSurface), m_server(&server), m_layerSurface(layerSurface) {
    if (m_layerSurface->output == nullptr) {
      m_layerSurface->output = m_server->preferredOutput();
    }
    if (m_layerSurface->output == nullptr) {
      kLog.error("no output for layer surface, destroying");
      wlr_layer_surface_v1_destroy(m_layerSurface);
      m_layerSurface = nullptr;
      return;
    }

    Output* out = output();
    if (out == nullptr) {
      kLog.error("layer surface output has no Output wrapper, destroying");
      wlr_layer_surface_v1_destroy(m_layerSurface);
      m_layerSurface = nullptr;
      return;
    }

    const auto layer = m_layerSurface->pending.layer;
    kLog.debug(
        "new layer surface ns={} layer={} output={} exclusive={}",
        m_layerSurface->namespace_ != nullptr ? m_layerSurface->namespace_ : "", static_cast<unsigned>(layer),
        m_layerSurface->output->name, m_layerSurface->pending.exclusive_zone
    );

    m_scene = wlr_scene_layer_surface_v1_create(out->layerTree(layer), m_layerSurface);
    if (m_scene == nullptr) {
      kLog.error("failed to create scene layer surface");
      wlr_layer_surface_v1_destroy(m_layerSurface);
      m_layerSurface = nullptr;
      return;
    }
    m_popupTree = wlr_scene_tree_create(out->layerPopupTree(layer));
    if (m_popupTree == nullptr) {
      kLog.error("failed to create layer popup tree");
      wlr_layer_surface_v1_destroy(m_layerSurface);
      m_scene = nullptr;
      m_layerSurface = nullptr;
      return;
    }
    m_popupTree->node.data = sceneNodeData(this);
    syncPopupTree();
    m_sceneUpdate.notify = onSceneUpdate;
    if (!wlr_scene_node_add_update_listener(&m_scene->tree->node, &m_sceneUpdate)) {
      kLog.error("failed to watch layer popup geometry");
      std::abort();
    }
    m_sceneDestroy.notify = onSceneDestroy;
    wl_signal_add(&m_scene->tree->node.events.destroy, &m_sceneDestroy);

    m_rule = resolveLayerRules(config(), ruleText(m_layerSurface->namespace_), layerOf(layer), m_server->uptimeMs());
    m_scene->tree->node.data = sceneNodeData(this);
    m_layerSurface->data = this;

    m_map.notify = onMap;
    wl_signal_add(&m_layerSurface->surface->events.map, &m_map);
    m_unmap.notify = onUnmap;
    // Snapshot before the scene helper disables its subsurface tree. The normal
    // buffer iterator intentionally skips disabled trees.
    wl_list_insert(&m_layerSurface->surface->events.unmap.listener_list, &m_unmap.link);
    m_commit.notify = onCommit;
    wl_signal_add(&m_layerSurface->surface->events.commit, &m_commit);
    m_destroy.notify = onDestroy;
    wl_signal_add(&m_layerSurface->events.destroy, &m_destroy);
    m_newPopup.notify = onNewPopup;
    wl_signal_add(&m_layerSurface->events.new_popup, &m_newPopup);

    m_server->registerAnimatable(this);
    notifyOutputScale();
  }

  LayerSurface::~LayerSurface() {
    m_server->unregisterAnimatable(this);
    if (m_sceneDestroy.link.next != nullptr) {
      wl_list_remove(&m_sceneUpdate.link);
      wl_list_remove(&m_sceneDestroy.link);
      wlr_scene_node_destroy(&m_popupTree->node);
    }
    if (m_map.link.next != nullptr) {
      wl_list_remove(&m_map.link);
      wl_list_remove(&m_unmap.link);
      wl_list_remove(&m_commit.link);
      wl_list_remove(&m_destroy.link);
      wl_list_remove(&m_newPopup.link);
    }
  }

  bool LayerSurface::hasActiveAnimations() const {
    if (m_fade.animating() || m_density.animating() || m_inks.animating()) {
      return true;
    }
    const DskSurfaceManager* dsk = m_server->dskSurfaces();
    if (dsk == nullptr) {
      return false;
    }
    const DskSurfaceManager::State* state = dsk->state(m_layerSurface->surface);
    if (state == nullptr) {
      return dsk->driven(m_layerSurface->surface);
    }
    // Loops never settle: they get frames only while someone can see them (dsk_shape_v1.loop).
    const bool shows = showsOnOutput(state->motion.value(SurfaceMotion::Property::Opacity)[0]);
    const auto needsFrames = [shows](const SurfaceMotion& motion) {
      return motion.settling() || (shows && motion.looping());
    };
    if (std::ranges::any_of(state->shapes, [&](const SurfaceMotion* shape) { return needsFrames(*shape); })) {
      return true;
    }
    return needsFrames(state->motion) || dsk->driven(m_layerSurface->surface);
  }

  bool LayerSurface::showsOnOutput(double opacity) const {
    const Output* out = output();
    int sceneX = 0;
    int sceneY = 0;
    // wlr_scene_node_coords is false when the node or a parent is disabled.
    return m_mapped && m_scene != nullptr && wlr_scene_node_coords(&m_scene->tree->node, &sceneX, &sceneY) && out != nullptr
        && out->wlr()->enabled && opacity > 0.0;
  }

  bool LayerSurface::tickAnimations(double nowMsec) {
    // A tracker in its interacting phase moves values from input, between ticks.
    // A surface hidden before and after the tick keeps its motion clock but skips scene updates: they damage the output.
    if (const DskSurfaceManager* dsk = m_server->dskSurfaces(); dsk != nullptr) {
      const DskSurfaceManager::State* state = dsk->state(m_layerSurface->surface);
      const auto shows = [&] { return state == nullptr || showsOnOutput(state->motion.value(SurfaceMotion::Property::Opacity)[0]); };
      const bool showedBefore = shows();
      const bool ticked = dsk->tick(m_layerSurface->surface, static_cast<uint32_t>(nowMsec));
      if ((ticked && (showedBefore || shows())) || dsk->driven(m_layerSurface->surface)) {
        applySurfaceMotion();
        applyFadeAlpha();
      }
      if (m_heldDensitySample && state != nullptr && !state->motion.settling()) {
        const auto [darkest, brightest] = *std::exchange(m_heldDensitySample, std::nullopt);
        densityChanged(m_density.sample(m_glass, darkest, brightest));
      }
    }
    const bool densityTicked = m_density.tick(nowMsec);
    if (densityTicked) {
      applyDensity();
    }
    const bool inksTicked = m_inks.tick(nowMsec);
    if (inksTicked) {
      applyInks();
    }
    const bool ticked = m_fade.tick(nowMsec);
    if (m_scene != nullptr) {
      bindAnimationEffect(&m_scene->tree->node, AnimationEvent::Layers, m_fade);
      bindAnimationEffect(&m_popupTree->node, AnimationEvent::Layers, m_fade);
    }
    if (!ticked) {
      return densityTicked || inksTicked;
    }
    applyFadeAlpha();
    return true;
  }

  bool LayerSurface::animatesOn(const Output* out) const { return output() == out; }

  void LayerSurface::applyFadeAlpha() {
    if (m_scene == nullptr) {
      return;
    }
    float alpha = fadeAlpha(
        {.animating = m_fade.animating(),
         .customEffect = effectRegistry().animationEffect(AnimationEvent::Layers) != nullptr},
        static_cast<float>(m_fade.current())
    );
    const DskSurfaceManager* dsk = m_server->dskSurfaces();
    if (const DskSurfaceManager::State* state = dsk != nullptr ? dsk->state(m_layerSurface->surface) : nullptr) {
      const float opacity =
          std::clamp(static_cast<float>(state->motion.value(SurfaceMotion::Property::Opacity)[0]), 0.0F, 1.0F);
      alpha *= opacity;
      // A fade-in leads with the blur (ease-out cubic), so the backdrop is frosted before the fill is opaque; a
      // fade-out drops the blur ahead of the fill (cubic), or the frost outlasts the content. The fade scales the blur
      // size, which the eye reads on a log scale: a linear fade looks fully frosted until its last frames.
      const bool fadingOut = state->motion.target(SurfaceMotion::Property::Opacity)[0] < opacity;
      const float lead = 1.0F - opacity;
      m_blurFade = fadingOut ? opacity * opacity * opacity : 1.0F - lead * lead * lead;
      m_blur.setFade(m_blurFade);
      for (SurfaceBlur& blur : m_shapeBlurs) {
        blur.setFade(m_blurFade);
      }
    }
    m_glassAlpha = alpha;
    m_blur.setAlpha(alpha * m_blurOpacity);
    for (std::size_t i = 0; i < m_shapeBlurs.size(); ++i) {
      m_shapeBlurs[i].setAlpha(alpha * (i < m_shapeBlurOpacity.size() ? m_shapeBlurOpacity[i] : 1.0F));
    }
    for (auto* tree : {m_scene->tree, m_popupTree}) {
      wlr_scene_node_for_each_buffer(
          &tree->node,
          [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* data) {
            wlr_scene_buffer_set_opacity(buffer, *static_cast<float*>(data));
          },
          &alpha
      );
    }
    if (alpha != m_surfaceAlpha) {
      m_surfaceAlpha = alpha;
      applySurfaceMotion();
    }
  }

  void LayerSurface::applyStroke(wlr_scene_tree* tree, const wlr_box* clip, int radius) {
    const DskSurfaceManager* dsk = m_server->dskSurfaces();
    const DskSurfaceManager::State* state = dsk != nullptr ? dsk->state(m_layerSurface->surface) : nullptr;
    const auto rgba = state != nullptr ? state->motion.value(SurfaceMotion::Property::Stroke) : SurfaceMotion::Value{};
    const float alpha = std::clamp(static_cast<float>(rgba[3]), 0.0F, 1.0F) * m_surfaceAlpha;
    constexpr int kWidth = 1;
    if (tree == nullptr || clip == nullptr || alpha <= 0.0F || clip->width <= 2 * kWidth
        || clip->height <= 2 * kWidth) {
      if (m_stroke != nullptr) {
        wlr_scene_node_set_enabled(&m_stroke->node, false);
      }
      return;
    }
    const float color[4]{
        std::clamp(static_cast<float>(rgba[0]), 0.0F, 1.0F) * alpha,
        std::clamp(static_cast<float>(rgba[1]), 0.0F, 1.0F) * alpha,
        std::clamp(static_cast<float>(rgba[2]), 0.0F, 1.0F) * alpha, alpha
    };
    if (m_stroke == nullptr) {
      m_stroke = wlr_scene_border_create(m_scene->tree, color, color);
      if (m_stroke == nullptr) {
        return;
      }
    }
    wlr_scene_border_set_colors(m_stroke, color, color);
    // The ring lies inside the clip, as the client's border lies inside its sheet.
    const BorderRing ring = makeBorderRing(clip->width - 2 * kWidth, clip->height - 2 * kWidth, radius, kWidth, 0);
    applyBorderGeometry(m_stroke, ring, kWidth, 0);
    wlr_scene_node_set_position(
        &m_stroke->node, tree->node.x + clip->x + kWidth + ring.box.x, tree->node.y + clip->y + kWidth + ring.box.y
    );
    wlr_scene_node_place_above(&m_stroke->node, &tree->node);
    wlr_scene_node_set_enabled(&m_stroke->node, true);
  }

  wlr_scene_tree* LayerSurface::surfaceTree() const {
    if (m_scene == nullptr) {
      return nullptr;
    }
    // wlr_scene_layer_surface_v1_create makes the surface tree the only tree child; blur and shadow are not trees.
    wlr_scene_node* child = nullptr;
    wl_list_for_each(child, &m_scene->tree->children, link) {
      if (child->type == WLR_SCENE_NODE_TREE) {
        return wlr_scene_tree_from_node(child);
      }
    }
    return nullptr;
  }

  void LayerSurface::applySurfaceMotion() {
    const DskSurfaceManager* dsk = m_server->dskSurfaces();
    const DskSurfaceManager::State* state = dsk != nullptr ? dsk->state(m_layerSurface->surface) : nullptr;
    wlr_scene_tree* tree = state != nullptr ? surfaceTree() : nullptr;
    if (tree == nullptr) {
      applyStroke(nullptr, nullptr, 0);
      for (wlr_scene_rect* fill : m_shapeFills) {
        wlr_scene_node_set_enabled(&fill->node, false);
      }
      for (auto& shadow : m_shapeShadows) {
        shadow->hide();
      }
      return;
    }
    using Property = SurfaceMotion::Property;
    const SurfaceMotion& motion = state->motion;
    const double scale = shownScale(motion, m_layerSurface->surface);
    const auto translate = shownTranslate(motion, scale);
    const double width = m_layerSurface->surface->current.width;
    const double height = m_layerSurface->surface->current.height;
    // Scale about the surface center. The scene takes surface units per scene unit, the inverse of the shown size.
    // Input follows: wlr_scene_node_at reports surface-local coordinates through the same scale.
    wlr_scene_subsurface_tree_set_scale(&tree->node, 1.0 / scale);
    wlr_scene_node_set_position(
        &tree->node, static_cast<int>(std::lround(translate[0] + width * (1.0 - scale) / 2.0)),
        static_cast<int>(std::lround(translate[1] + height * (1.0 - scale) / 2.0))
    );

    // The protocol's clip is in surface-local px; the tree clip and corner box are in scene units.
    const auto& clip = motion.value(Property::Clip);
    const wlr_box clipBox{
        static_cast<int>(std::lround(clip[0] * scale)), static_cast<int>(std::lround(clip[1] * scale)),
        static_cast<int>(std::lround(clip[2] * scale)), static_cast<int>(std::lround(clip[3] * scale))
    };
    const bool clipped = clipBox.width > 0 && clipBox.height > 0;
    const int radius = static_cast<int>(std::lround(motion.value(Property::Radius)[0] * scale));
    // With a stroke the surface stops 1 px inside the clip, so the ring shows the blur through it as the client's own
    // hairline does, instead of lying on the opaque fill. The tree clip cuts the corner mask's 1 px outer fringe.
    const bool stroked = clipped && motion.value(Property::Stroke)[3] > 0.0 && clipBox.width > 2 && clipBox.height > 2;
    const wlr_box fillBox =
        stroked ? wlr_box{clipBox.x + 1, clipBox.y + 1, clipBox.width - 2, clipBox.height - 2} : clipBox;
    wlr_scene_tree_set_clip(tree, clipped ? &fillBox : nullptr);
    struct Corners {
      int radius;
      const wlr_box* box;
    } corners{stroked ? std::max(radius - 1, 0) : radius, clipped ? &fillBox : nullptr};
    wlr_scene_node_for_each_buffer(
        &tree->node,
        [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* data) {
          const auto* c = static_cast<const Corners*>(data);
          wlr_scene_buffer_set_corner_radius(buffer, c->radius);
          wlr_scene_buffer_set_corner_box(buffer, c->box);
        },
        &corners
    );
    applyStroke(tree, clipped ? &clipBox : nullptr, radius);

    updateBlur();
    // dsk_shape_v1 elevation: one shadow per shape, under its clip, moved with the surface.
    std::size_t shadowCount = 0;
    for (const SurfaceMotion* shapeMotion : state->shapes) {
      const auto& c = shapeMotion->value(Property::Clip);
      const double shapeLevel = std::clamp(shapeMotion->value(Property::Elevation)[0], 0.0, 2.0);
      if (c[2] <= 0.0 || c[3] <= 0.0 || shapeLevel < 0.005 || shapeMotion->value(Property::Rotation)[0] != 0.0) {
        continue;
      }
      if (m_shapeShadows.size() <= shadowCount) {
        m_shapeShadows.push_back(std::make_unique<SurfaceShadow>());
      }
      SurfaceShadow& shadow = *m_shapeShadows[shadowCount++];
      shadow.setStyle(elevationStyle(shapeLevel));
      shadow.setBackdropLuminance(m_backdropLuminance);
      shadow.setAlpha(static_cast<float>(shapeOpacity(*state, *shapeMotion)));
      const auto px = [scale](double v) { return static_cast<int>(std::lround(v * scale)); };
      shadow.update(
          m_scene->tree, px(c[2]), px(c[3]), 0, px(shapeMotion->value(Property::Radius)[0]), 0, tree->node.x + px(c[0]),
          tree->node.y + px(c[1])
      );
    }
    for (std::size_t i = shadowCount; i < m_shapeShadows.size(); ++i) {
      m_shapeShadows[i]->hide();
    }
    // dsk_shape_v1 fill: a flat rounded rect over the glass and under the content; it fades with the surface.
    const double surfaceOpacity = std::clamp(motion.value(Property::Opacity)[0], 0.0, 1.0);
    std::size_t fillCount = 0;
    for (const SurfaceMotion* shapeMotion : state->shapes) {
      const auto& c = shapeMotion->value(Property::Clip);
      const auto& fill = shapeMotion->value(Property::Fill);
      if (c[2] <= 0.0 || c[3] <= 0.0 || fill[3] <= 0.0 || shapeMotion->value(Property::Rotation)[0] != 0.0) {
        continue;
      }
      if (m_shapeFills.size() <= fillCount) {
        static constexpr float kClear[4] = {0.0F, 0.0F, 0.0F, 0.0F};
        wlr_scene_rect* created = wlr_scene_rect_create(m_scene->tree, 1, 1, kClear);
        if (created == nullptr) {
          break;
        }
        m_shapeFills.push_back(created);
      }
      wlr_scene_rect* rect = m_shapeFills[fillCount++];
      const auto px = [scale](double v) { return static_cast<int>(std::lround(v * scale)); };
      const double alpha = std::clamp(fill[3], 0.0, 1.0) * surfaceOpacity * shapeOpacity(*state, *shapeMotion);
      // Premultiplied, as the scene renders rects.
      const float color[4] = {static_cast<float>(std::clamp(fill[0], 0.0, 1.0) * alpha),
                              static_cast<float>(std::clamp(fill[1], 0.0, 1.0) * alpha),
                              static_cast<float>(std::clamp(fill[2], 0.0, 1.0) * alpha), static_cast<float>(alpha)};
      wlr_scene_rect_set_size(rect, px(c[2]), px(c[3]));
      wlr_scene_rect_set_color(rect, color);
      wlr_scene_rect_set_corner_radius(rect, px(shapeMotion->value(Property::Radius)[0]));
      wlr_scene_node_set_position(&rect->node, tree->node.x + px(c[0]), tree->node.y + px(c[1]));
      wlr_scene_node_place_below(&rect->node, &tree->node);
      wlr_scene_node_set_enabled(&rect->node, true);
    }
    for (std::size_t i = fillCount; i < m_shapeFills.size(); ++i) {
      wlr_scene_node_set_enabled(&m_shapeFills[i]->node, false);
    }
    const double level = std::clamp(motion.value(Property::Elevation)[0], 0.0, 2.0);
    if (level < 0.005) {
      m_shadow.hide();
      return;
    }
    m_shadow.setStyle(elevationStyle(level));
    // The shadow fades with the surface: a sheet that fades out on close takes its shadow with it.
    m_shadowOpacity = static_cast<float>(shapeOpacity(*state, motion));
    m_shadow.setBackdropLuminance(m_backdropLuminance);
    m_shadow.setAlpha(m_shadowOpacity);
    // The shadow follows the visible rect: the clip when set, else the whole surface, after translate and scale.
    const wlr_box shape = clipped ? clipBox
                                  : wlr_box{0, 0, static_cast<int>(std::lround(width * scale)),
                                            static_cast<int>(std::lround(height * scale))};
    m_shadow.update(
        m_scene->tree, shape.width, shape.height, 0, corners.radius, 0, tree->node.x + shape.x, tree->node.y + shape.y
    );
  }

  void LayerSurface::beginCloseAnimation(wlr_scene_tree* tree) {
    Output* out = output();
    const auto& animation = config().animation;
    const auto& layers = animation.layers;
    if (out == nullptr || m_scene == nullptr || !animation.enabled || !layers.enabled) {
      return;
    }

    const uint32_t layer = m_layerSurface->current.layer;
    wlr_scene_tree* parentTree = tree == m_popupTree ? out->layerPopupTree(layer) : out->layerTree(layer);
    wlr_scene_tree* snap = wlr_scene_tree_create(parentTree);
    if (snap == nullptr) {
      return;
    }
    wlr_scene_node_set_position(&snap->node, tree->node.x, tree->node.y);

    struct CopyCtx {
      wlr_scene_tree* snap;
      int rootX;
      int rootY;
      int buffersCopied;
      DskSurfaceManager* dsk;
    };
    CopyCtx ctx{snap, tree->node.x, tree->node.y, 0, m_server->dskSurfaces()};
    wlr_scene_node_for_each_buffer(
        &tree->node,
        [](wlr_scene_buffer* src, int sx, int sy, void* data) {
          auto* c = static_cast<CopyCtx*>(data);
          if (src->buffer == nullptr || !src->node.enabled) {
            return;
          }
          wlr_scene_buffer* copy = wlr_scene_buffer_create(c->snap, src->buffer);
          if (copy == nullptr) {
            return;
          }
          wlr_scene_node_set_position(&copy->node, sx - c->rootX, sy - c->rootY);
          if (src->dst_width > 0 && src->dst_height > 0) {
            wlr_scene_buffer_set_dest_size(copy, src->dst_width, src->dst_height);
          }
          if (src->src_box.width > 0 && src->src_box.height > 0) {
            wlr_scene_buffer_set_source_box(copy, &src->src_box);
          }
          wlr_scene_buffer_set_transform(copy, src->transform);
          wlr_scene_buffer_set_corner_radii(copy, src->corners);
          wlr_scene_buffer_set_corner_box(copy, &src->corner_box);
          wlr_scene_buffer_set_opacity(copy, src->opacity);
          wlr_scene_buffer_copy_color(copy, src);
          if (c->dsk != nullptr) {
            const wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(src);
            if (sceneSurface != nullptr ? c->dsk->secureTree(sceneSurface->surface) : c->dsk->secureCopy(src)) {
              c->dsk->markSecureCopy(copy);
            }
          }
          ++c->buffersCopied;
        },
        &ctx
    );

    if (ctx.buffersCopied == 0) {
      wlr_scene_node_destroy(&snap->node);
      return;
    }

    wlr_scene_node_copy_animations_for_snapshot(&snap->node, &tree->node);
    (void)m_server->animateCloseSnapshot(
        out, snap, snap, {}, {},
        Server::CloseSnapshotOverrides{
            .durationMs = layers.durationMs, .curve = layers.curve, .style = "fade", .event = AnimationEvent::Layers
        }
    );
    out->requestFrame();
  }

  Output* LayerSurface::output() const {
    if (m_layerSurface == nullptr || m_layerSurface->output == nullptr) {
      return nullptr;
    }
    return static_cast<Output*>(m_layerSurface->output->data);
  }

  void LayerSurface::notifyOutputScale() {
    Output* out = output();
    if (out == nullptr || m_layerSurface == nullptr) {
      return;
    }
    wlr_layer_surface_v1_for_each_surface(m_layerSurface, &Output::notifySurfaceScaleIter, out);
    wlr_layer_surface_v1_for_each_popup_surface(m_layerSurface, &Output::notifySurfaceScaleIter, out);
  }

  bool LayerSurface::exclusiveKeyboard() const {
    return acceptsKeyboard()
        && m_layerSurface->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
  }

  bool LayerSurface::acceptsKeyboard() const {
    if (!m_mapped || m_layerSurface == nullptr) {
      return false;
    }
    if (m_layerSurface->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_TOP) {
      if (Output* out = output(); out != nullptr && out->hasFullscreenView()) {
        return false;
      }
    }
    const auto interactivity = m_layerSurface->current.keyboard_interactive;
    return interactivity == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE
        || interactivity == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND;
  }

  bool LayerSurface::hasKeyboardFocus() const {
    return m_layerSurface != nullptr && fromSurface(m_server->seat()->wlr()->keyboard_state.focused_surface) == this;
  }

  LayerSurface::Stacking LayerSurface::stacking() const {
    static constexpr std::array<std::string_view, 3> kStatus = {
        "andromeda-live-activity", "andromeda-osd", "andromeda-notification"};
    const char* ns = m_layerSurface != nullptr ? m_layerSurface->namespace_ : nullptr;
    if (ns == nullptr) {
      return Stacking::Normal;
    }
    const std::string name = currentLayerNamespace(ns);
    if (name == "andromeda-screenshot-region") {
      return Stacking::Cover;
    }
    return name.starts_with("andromeda-bar-") || std::ranges::find(kStatus, name) != kStatus.end() ? Stacking::Status
                                                                                                    : Stacking::Normal;
  }

  void LayerSurface::raise() {
    if (m_scene != nullptr) {
      wlr_scene_node_raise_to_top(&m_scene->tree->node);
      wlr_scene_node_raise_to_top(&m_popupTree->node);
    }
  }

  void LayerSurface::reparentToLayer(uint32_t layer) {
    Output* out = output();
    if (out == nullptr || m_scene == nullptr) {
      return;
    }
    wlr_scene_node_reparent(&m_popupTree->node, out->layerPopupTree(layer));
    wlr_scene_node_reparent(&m_scene->tree->node, out->layerTree(layer));
    m_server->raiseStatusSurfaces();
  }

  void LayerSurface::syncPopupTree() {
    wlr_scene_node_set_position(&m_popupTree->node, m_scene->tree->node.x, m_scene->tree->node.y);
    wlr_scene_node_set_enabled(&m_popupTree->node, m_mapped && m_scene->tree->node.enabled);
  }

  void LayerSurface::onSceneUpdate(wl_listener* listener, void* data) {
    LayerSurface* self = wl_container_of(listener, self, m_sceneUpdate); // NOLINT(modernize-use-auto)
    if (data == &self->m_scene->tree->node) {
      self->syncPopupTree();
    }
  }

  void LayerSurface::onSceneDestroy(wl_listener* listener, void* /*data*/) {
    LayerSurface* self = wl_container_of(listener, self, m_sceneDestroy); // NOLINT(modernize-use-auto)
    wl_list_remove(&self->m_sceneUpdate.link);
    wl_list_remove(&self->m_sceneDestroy.link);
    self->m_sceneUpdate.link.next = nullptr;
    self->m_sceneDestroy.link.next = nullptr;
    self->m_shadow.reset();
    for (auto& shadow : self->m_shapeShadows) {
      shadow->reset();
    }
    self->m_stroke = nullptr; // a child of the destroyed scene tree
    self->m_shapeFills.clear(); // children of the destroyed scene tree
    wlr_scene_node_destroy(&self->m_popupTree->node);
    self->m_popupTree = nullptr;
  }

  void LayerSurface::focus() {
    if (m_server->sessionLocked() || !acceptsKeyboard()) {
      return;
    }

    wlr_seat* seat = m_server->seat()->wlr();
    wlr_surface* surface = m_layerSurface->surface;
    // The last window stays activated under a layer: panels and overlays do not change which window is active.
    if (seat->keyboard_state.focused_surface == surface) {
      return;
    }

    // End any keyboard grab (e.g. xdg_popup) that would intercept the enter and block focus from reaching this layer
    // surface. Pointer/touch grabs remain intact so the popup stays visually mapped.
    wlr_seat_keyboard_end_grab(seat);

    // Give the layer seat keyboard focus so clients (e.g. Noctalia) receive Escape.
    m_server->notifyKeyboardEnter(surface);
    m_server->refreshOutputPolicies();
  }

  void LayerSurface::focusForPopupGrab() {
    if (m_server->sessionLocked() || !acceptsKeyboard() || hasKeyboardFocus()) {
      return;
    }
    if (const LayerSurface* exclusive = m_server->exclusiveKeyboardLayer(); exclusive != nullptr && exclusive != this) {
      return;
    }

    // focus() would end the popup's keyboard grab, and wlroots answers that by dismissing the popup. Enter past it.
    m_server->notifyKeyboardEnter(m_layerSurface->surface, Server::KeyboardGrab::Bypass);
    m_server->refreshOutputPolicies();
  }

  SurfaceBlurOptions LayerSurface::blurOptions() const {
    return SurfaceBlurOptions{
        .ignoreAlpha = static_cast<float>(m_rule.ignoreAlpha.value_or(0.0)),
        .enabled = m_rule.blur.value_or(false),
        .optimized = m_rule.optimized,
    };
  }

  SurfaceBlurOptions LayerSurface::popupBlurOptions() const {
    return SurfaceBlurOptions{
        .ignoreAlpha = static_cast<float>(m_rule.ignoreAlpha.value_or(0.0)),
        .enabled = m_rule.blurPopups.value_or(false),
        .optimized = m_rule.optimized,
    };
  }

  const pixman_region32_t* LayerSurface::clientBlurRegion(wlr_surface* surface) const {
    const BackgroundEffectManager* effects = m_server->backgroundEffects();
    return effects != nullptr ? effects->blurRegion(surface) : nullptr;
  }

  void LayerSurface::unconstrainPopup(wlr_xdg_popup* popup) {
    Output* out = output();
    if (out == nullptr || m_scene == nullptr) {
      return;
    }

    int width = 0;
    int height = 0;
    wlr_output_effective_resolution(m_layerSurface->output, &width, &height);

    // wlroots expects the box in the root layer surface coordinate system and
    // translates it through every ancestor popup itself.
    const wlr_box box = {
        .x = -m_scene->tree->node.x,
        .y = -m_scene->tree->node.y,
        .width = width,
        .height = height,
    };
    wlr_xdg_popup_unconstrain_from_box(popup, &box);
  }

  int LayerSurface::pollBackdrop() {
    m_nodeLuminance.resize(m_shapeBlurs.size() + 1);
    bool sampled = false;
    bool pending = false;
    for (std::size_t i = 0; i <= m_shapeBlurs.size(); ++i) {
      SurfaceBlur& blur = i == 0 ? m_blur : m_shapeBlurs[i - 1];
      fx_backdrop_luminance sample{};
      if (blur.pollBackdrop(&sample)) {
        m_nodeLuminance[i] = sample;
        sampled = true;
      }
      pending = pending || blur.backdropPending();
    }
    double weighted = 0.0;
    double weightedLower = 0.0;
    double weightedUpper = 0.0;
    double area = 0.0;
    for (std::size_t i = 0; i < m_nodeLuminance.size() && i < m_nodeArea.size(); ++i) {
      if (m_nodeLuminance[i] && m_nodeArea[i] > 0) {
        const double nodeArea = m_nodeArea[i];
        weighted += static_cast<double>(m_nodeLuminance[i]->mean) * nodeArea;
        weightedLower += static_cast<double>(m_nodeLuminance[i]->lower) * nodeArea;
        weightedUpper += static_cast<double>(m_nodeLuminance[i]->upper) * nodeArea;
        area += nodeArea;
      }
    }
    if (sampled && area > 0.0) {
      m_backdropLuminance = static_cast<float>(weighted / area);
      // One density covers every piece: it follows what lies behind most of the surface, so a dark sliver behind one
      // piece does not thicken them all.
      const auto darkest = static_cast<float>(weightedLower / area);
      const auto brightest = static_cast<float>(weightedUpper / area);
      m_shadow.setBackdropLuminance(m_backdropLuminance);
      for (const auto& shape : m_shapeShadows) {
        shape->setBackdropLuminance(m_backdropLuminance);
      }
      // An opening sheet samples a moving region: each sample would retint the client's labels in every frame of the
      // motion. After the first measurement, the density follows the settled sheet only.
      const DskSurfaceManager* dsk = m_server->dskSurfaces();
      const DskSurfaceManager::State* state = dsk != nullptr ? dsk->state(m_layerSurface->surface) : nullptr;
      if (m_density.measured() && state != nullptr && state->motion.settling()) {
        m_heldDensitySample = {darkest, brightest};
      } else {
        m_heldDensitySample.reset();
        densityChanged(m_density.sample(m_glass, darkest, brightest));
      }
    }
    constexpr int kBackdropRecheckMs = 16;
    int recheckMs = pending ? kBackdropRecheckMs : 0;
    for (const int dueMs : {area > 0.0 ? sendLuminance(sampled) : 0, area > 0.0 ? measureInks(sampled) : 0}) {
      recheckMs = dueMs > 0 && (recheckMs == 0 || dueMs < recheckMs) ? dueMs : recheckMs;
    }
    return recheckMs;
  }

  void LayerSurface::syncInks(const DskSurfaceManager::State* state) {
    std::vector<RoleInks::Piece> pieces;
    m_role = state != nullptr ? readRoleGlass(state->motion) : std::nullopt;
    if (m_role) {
      pieces.push_back({.identity = 0, .glass = *m_role});
    }
    if (state != nullptr) {
      for (const DskSurfaceManager::ShapeMotion* shape : state->shapes) {
        if (const auto role = readRoleGlass(*shape)) {
          const auto& clip = shape->target(SurfaceMotion::Property::Clip);
          const bool grown = role->becomes == glass::Role::Bar && std::min(clip[2], clip[3]) > glass::kBarSide;
          pieces.push_back({.identity = shape->identity, .glass = *role, .grown = grown});
        }
      }
    }
    Output* out = output();
    m_inks.sync(
        pieces, config().appearance.scheme == ColorScheme::Light, out != nullptr ? &out->inkGroups() : nullptr,
        wl_resource_get_client(m_layerSurface->resource)
    );
    const WorkspaceGroup* group = out != nullptr ? out->workspaceGroup() : nullptr;
    if (m_inks.followsBackdrop() && group != nullptr && group->active() != nullptr) {
      m_inks.recall(group->active()->id(), true);
    }
  }

  int LayerSurface::measureInks(bool sampled) {
    const DskSurfaceManager* dsk = m_server->dskSurfaces();
    const DskSurfaceManager::State* state = dsk != nullptr ? dsk->state(m_layerSurface->surface) : nullptr;
    if (state == nullptr || !m_inks.followsBackdrop()) {
      return 0;
    }
    const Output* out = output();
    const WorkspaceGroup* group = out != nullptr ? out->workspaceGroup() : nullptr;
    const Workspace* active = group != nullptr ? group->active() : nullptr;
    const bool sliding = group != nullptr && group->slideActive();
    const bool moving = sliding || state->motion.settling()
        || std::ranges::any_of(state->shapes, [](const SurfaceMotion* shape) { return shape->settling(); });
    if (sampled && active != nullptr) {
      m_inksSampledOn = active->id();
    }
    if (active != nullptr && group->slideSettling() && m_inksRecalled != active->id()) {
      m_inksRecalled = active->id();
      m_inksSampledOn.clear();
      m_inks.recall(active->id());
    }
    if (!sliding) {
      m_inksRecalled.clear();
    }
    const auto addNode = [this](std::uint64_t identity, std::size_t node) {
      if (node >= m_nodeLuminance.size() || !m_nodeLuminance[node] || m_nodeArea[node] <= 0) {
        return;
      }
      for (const float brightness : m_nodeLuminance[node]->samples) {
        m_inks.addPatch(identity, brightness, static_cast<float>(m_nodeArea[node]));
      }
    };
    if (m_shapeMaterials.empty() && m_role) {
      addNode(0, 0);
    }
    for (std::size_t i = 0; i < m_shapeMaterials.size(); ++i) {
      const ShapeMaterial& shape = m_shapeMaterials[i];
      // A merged group measures once, through the node that draws it.
      if (shape.role && (shape.node == i || shape.role->group == 0)) {
        addNode(shape.identity, shape.node);
      }
    }
    int dueMs = 0;
    m_inks.measure(moving, std::chrono::steady_clock::now(), dueMs);
    applyInks();
    if (!moving && !m_inks.flipHeld() && active != nullptr && m_inksSampledOn == active->id()) {
      if (m_inks.rememberedWorkspaces() > group->workspaceCount() * 2) {
        std::vector<std::string> known;
        for (std::size_t i = 0; i < group->workspaceCount(); ++i) {
          known.push_back(group->workspaceAt(i)->id());
        }
        m_inks.keepWorkspaces(known);
      }
      m_inks.remember(active->id());
    }
    return dueMs;
  }

  void LayerSurface::applyInks() {
    if (m_shapeMaterials.empty() && m_role) {
      m_blur.setGlass(roleLook(*m_role, m_inks.shown(0)));
    }
    for (std::size_t i = 0; i < m_shapeMaterials.size(); ++i) {
      ShapeMaterial& shape = m_shapeMaterials[i];
      if (!shape.role) {
        continue;
      }
      shape.look = roleLook(*shape.role, m_inks.shown(shape.identity));
      if (shape.node == i && i <= m_shapeBlurs.size()) {
        (i == 0 ? m_blur : m_shapeBlurs[i - 1]).setGlass(shape.look);
      }
    }
    if (const DskSurfaceManager* dsk = m_server->dskSurfaces()) {
      for (const RoleInks::Change& change : m_inks.takeChanges()) {
        dsk->sendInk(m_layerSurface->surface, change.identity, change.ink, change.animate);
      }
    }
    if (Output* out = m_inks.animating() ? output() : nullptr) {
      out->requestFrame();
    }
  }

  int LayerSurface::sendLuminance(bool sampled) {
    const DskSurfaceManager* dsk = m_server->dskSurfaces();
    const DskSurfaceManager::State* state = dsk != nullptr ? dsk->state(m_layerSurface->surface) : nullptr;
    if (state == nullptr || !state->probe) {
      return 0;
    }
    const auto now = std::chrono::steady_clock::now();
    // The glass or what lies behind it is in motion (its own dsk motion, as for the density, or a workspace slide).
    const Output* out = output();
    const WorkspaceGroup* group = out != nullptr ? out->workspaceGroup() : nullptr;
    const bool sliding = state->motion.settling() || (group != nullptr && group->slideActive());
    const Workspace* landing = group != nullptr && group->slideSettling() ? group->active() : nullptr;
    if (sampled && group != nullptr && group->active() != nullptr) {
      m_sampledOn = group->active()->id();
    }
    if (landing != nullptr && m_landingSent != landing->id()) {
      m_landingSent = landing->id();
      m_sampledOn.clear();
      if (const auto it = m_remembered.find(landing->id()); it != m_remembered.end()) {
        const Remembered& remembered = it->second;
        if (remembered.luminance && m_luminance.sent != remembered.luminance) {
          m_luminance.deliver(*remembered.luminance, *remembered.luminance);
          dsk->sendLuminance(m_layerSurface->surface, *remembered.luminance);
        }
        for (std::size_t i = 0; i < m_shapeProbes.size(); ++i) {
          auto& probe = m_shapeProbes[i];
          const auto shape = std::ranges::find(remembered.shapes, probe.identity, &std::pair<uint64_t, fx_backdrop_luminance>::first);
          const auto& sent = probe.stream.sent;
          if (shape == remembered.shapes.end()
              || (sent && sent->median == shape->second.median && sent->darkest == shape->second.darkest
                  && sent->brightest == shape->second.brightest)) {
            continue;
          }
          probe.stream.deliver(shape->second, shape->second.median);
          dsk->sendShapeLuminance(m_layerSurface->surface, m_shapeMaterials[i].source, probe.identity,
                                  shape->second.median, shape->second.darkest, shape->second.brightest);
        }
      }
    }
    if (!sliding) {
      m_landingSent.clear();
    }
    int dueMs = 0;
    const auto nearValue = [](float a, float b) { return std::abs(a - b) < glass::kAdaptDeadband; };
    if (adapt::due(m_luminance, m_backdropLuminance, m_backdropLuminance, nearValue, sliding, now, dueMs)) {
      m_luminance.deliver(m_backdropLuminance, m_backdropLuminance);
      dsk->sendLuminance(m_layerSurface->surface, m_backdropLuminance);
    }
    const auto nearSample = [](const fx_backdrop_luminance& a, const fx_backdrop_luminance& b) {
      return std::abs(a.median - b.median) < glass::kAdaptDeadband
          && std::abs(a.darkest - b.darkest) < glass::kAdaptDeadband
          && std::abs(a.brightest - b.brightest) < glass::kAdaptDeadband;
    };
    for (std::size_t i = 0; i < m_shapeProbes.size(); ++i) {
      auto& probe = m_shapeProbes[i];
      const auto& sample = m_nodeLuminance[probe.node];
      if (!sample || m_nodeArea[probe.node] <= 0) {
        continue;
      }
      if (!adapt::due(probe.stream, *sample, sample->median, nearSample, sliding, now, dueMs)) {
        continue;
      }
      probe.stream.deliver(*sample, sample->median);
      dsk->sendShapeLuminance(m_layerSurface->surface, m_shapeMaterials[i].source, probe.identity,
                              sample->median, sample->darkest, sample->brightest);
    }
    // With nothing moving and no flip held, the sent values are what the glass shows over this workspace, once a sample
    // of it came in after the slide's first frame; a still backdrop brings no further sample.
    const bool flipHeld = m_luminance.flip
        || std::ranges::any_of(m_shapeProbes, [](const ShapeProbe& probe) { return probe.stream.flip.has_value(); });
    if (!sliding && !flipHeld && group != nullptr && group->active() != nullptr && m_sampledOn == group->active()->id()) {
      // Workspaces that are gone leave their entries; drop them once the map outgrows the group.
      if (m_remembered.size() > group->workspaceCount() * 2) {
        std::erase_if(m_remembered, [group](const auto& entry) {
          for (std::size_t i = 0; i < group->workspaceCount(); ++i) {
            if (group->workspaceAt(i)->id() == entry.first) {
              return false;
            }
          }
          return true;
        });
      }
      Remembered& remembered = m_remembered[group->active()->id()];
      remembered.luminance = m_luminance.sent;
      remembered.shapes.clear();
      for (const auto& probe : m_shapeProbes) {
        if (probe.stream.sent) {
          remembered.shapes.emplace_back(probe.identity, *probe.stream.sent);
        }
      }
    }
    return dueMs;
  }

  void LayerSurface::densityChanged(bool glides) {
    const DskSurfaceManager* dsk = m_server->dskSurfaces();
    if (dsk != nullptr && m_density.measured()) {
      dsk->sendDensity(m_layerSurface->surface, m_density.target());
    }
    if (glides) {
      if (Output* out = output()) {
        out->requestFrame();
      }
    }
    applyDensity();
  }

  void LayerSurface::applyDensity() {
    // The compositor draws the client's tint over the blur, raised by the density.
    const auto& tint = m_glass.tint;
    const float amount = m_density.amount(tint[3], m_glass.dense);
    const std::array<float, 3> rgb{tint[0], tint[1], tint[2]};
    m_blur.setTintMix(rgb, amount);
    for (std::size_t i = 0; i < m_shapeBlurs.size(); ++i) {
      if (i + 1 < m_shapeMaterials.size()) {
        // A shape's own tint, raised by the density the first shape measured.
        const auto& own = m_shapeMaterials[i + 1].glass.tint;
        const float ownDense = m_shapeMaterials[i + 1].glass.dense;
        const float ownAmount = m_density.amount(own[3], ownDense);
        m_shapeBlurs[i].setTintMix({own[0], own[1], own[2]}, ownAmount);
      } else {
        m_shapeBlurs[i].setTintMix(rgb, amount);
      }
    }
  }

  void LayerSurface::updateBlur() {
    const wlr_box box{0, 0, m_layerSurface->surface->current.width, m_layerSurface->surface->current.height};
    SurfaceBlurOptions options = blurOptions();
    // A client blur region (ext-background-effect-v1) turns blur on unless a layer rule turns it off; the blur draws
    // only inside the region.
    std::optional<wlr_box> clip;
    const BackgroundEffectManager* effects = m_server->backgroundEffects();
    const pixman_region32_t* region = effects != nullptr ? effects->blurRegion(m_layerSurface->surface) : nullptr;
    // The blur is not under the surface tree, so a dsk_surface_v1 clip and its corners are applied here too.
    std::optional<wlr_box> dskClip;
    bool dskClipRounded = false;
    // The surface tree moves with the dsk translate; the blur node is its sibling, so it moves by the same offset.
    wlr_box nodeBox = box;
    fx_corner_radii corners = corner_radii_none();
    double motionScale = 1.0;
    const DskSurfaceManager* dsk = m_server->dskSurfaces();
    const DskSurfaceManager::State* state = dsk != nullptr ? dsk->state(m_layerSurface->surface) : nullptr;
    if (state != nullptr) {
      m_glass = readDskGlass(*state, state->motion);
    } else {
      // No dsk state: the client's last tint stays, as before its first dsk commit.
      m_glass = DskGlass{.tint = m_glass.tint};
    }
    syncInks(state);
    std::optional<GlassLook> look = m_role
        ? std::optional(roleLook(*m_role, m_inks.shown(0)))
        : materialLook(m_glass, false, static_cast<float>(std::min(box.width, box.height)));
    // The glass whose backdrop decides an ink is measured, like glass with a tint density.
    const auto inkFollows = [](const std::optional<RoleGlass>& role) {
      return role && (glass::followsBackdrop(role->from) || glass::followsBackdrop(role->to));
    };
    bool frontInkFollows = inkFollows(m_role);
    applyDskGlass(m_blur, m_glass, look);
    if (state != nullptr) {
      const auto& c = state->motion.value(SurfaceMotion::Property::Clip);
      const double scale = shownScale(state->motion, m_layerSurface->surface);
      const wlr_box scaled{
          static_cast<int>(std::lround(c[0] * scale)), static_cast<int>(std::lround(c[1] * scale)),
          static_cast<int>(std::lround(c[2] * scale)), static_cast<int>(std::lround(c[3] * scale))
      };
      const auto translate = shownTranslate(state->motion, scale);
      nodeBox.x = static_cast<int>(std::lround(translate[0] + box.width * (1.0 - scale) / 2.0));
      nodeBox.y = static_cast<int>(std::lround(translate[1] + box.height * (1.0 - scale) / 2.0));
      // The surface tree shows the buffer at this scale, so the blur node and the client region shrink with it;
      // a full-size blur would draw a second, offset shape during a scale open or close.
      nodeBox.width = static_cast<int>(std::lround(box.width * scale));
      nodeBox.height = static_cast<int>(std::lround(box.height * scale));
      motionScale = scale;
      if (scaled.width > 0 && scaled.height > 0) {
        dskClip = scaled;
        dskClip->x += nodeBox.x;
        dskClip->y += nodeBox.y;
        const double radius = state->motion.value(SurfaceMotion::Property::Radius)[0] * scale;
        dskClipRounded = radius > 0.0;
        corners = corner_radii_all(radius > 0.0 ? static_cast<int>(std::ceil(radius)) + kBlurCornerSlack : 0);
      }
    }
    // A client blur region is the exact shape, so the alpha test of blur_ignore_alpha must not cut it: a clear liquid
    // tint (alpha 0.34) would lose its whole blur.
    // dsk glass (v24): the clip shape is the surface glass, with no client region.
    const bool clipGlass = dskClip && state->motion.value(SurfaceMotion::Property::Glass)[0] >= 0.5;
    if ((region != nullptr || clipGlass) && m_rule.blur.value_or(true)) {
      options.ignoreAlpha = 0.0F;
    }
    std::vector<RoundedShape> shapes;
    std::vector<wlr_box> shapeClips;
    // Merged glass (kMergeReach): the shapes a group leader draws as one; a member that is not its leader draws nothing.
    std::vector<std::vector<SurfaceBlur::MergedShape>> merges;
    std::vector<std::optional<std::size_t>> mergedInto;
    const char* ns = m_layerSurface->namespace_;
    // The switcher's cards are a stack of separate rounded glasses: they never merge, and a card hides the glass under it.
    const bool switcher = ns != nullptr && currentLayerNamespace(ns) == kWindowSwitcherNamespace;
    std::vector<pixman_region32_t> glassOcclusion;
    // A card's weight in the surface density: the part the cards above leave visible.
    const auto uncoveredArea = [&glassOcclusion](int area, std::size_t shape) {
      if (shape >= glassOcclusion.size()) {
        return area;
      }
      int nrects = 0;
      const pixman_box32_t* rects = pixman_region32_rectangles(&glassOcclusion[shape], &nrects);
      for (int r = 0; r < nrects; ++r) {
        area -= (rects[r].x2 - rects[r].x1) * (rects[r].y2 - rects[r].y1);
      }
      return std::max(0, area);
    };
    const int mergeReach = static_cast<int>(std::lround(glass::kMergeReach * motionScale));
    // The first shape drawn by m_shapeBlurs: 1 when m_blur draws shapes[0], 0 when m_blur draws a region.
    std::size_t firstShapeBlur = 1;
    // The backdrop area a blur samples, its weight in the surface density: a rotated shape's clip only bounds it.
    const auto sampledArea = [](const RoundedShape* shape, const wlr_box& clip) {
      const int area = clip.width * clip.height;
      if (shape == nullptr || shape->rotation == 0.0 || !shape->exact) {
        return area;
      }
      return std::min(area, static_cast<int>(std::lround(shape->exact->width * shape->exact->height)));
    };
    pixman_region32_t rest;
    pixman_region32_init(&rest);
    // dsk_shape_v1 (v10): the client names its glass shapes, so its blur region is not used for glass.
    m_shapeMaterials.clear();
    if (state != nullptr && m_rule.blur.value_or(true)) {
      for (std::size_t source = 0; source < state->shapes.size(); ++source) {
        const DskSurfaceManager::ShapeMotion* shape = state->shapes[source];
        const auto& c = shape->value(SurfaceMotion::Property::Clip);
        // A fill makes a flat shape (applySurfaceMotion): no glass, and the surface keeps its own.
        if (c[2] <= 0.0 || c[3] <= 0.0 || shape->value(SurfaceMotion::Property::Fill)[3] > 0.0) {
          continue;
        }
        RoundedShape rounded{
            .box = wlr_box{static_cast<int>(std::lround(c[0])), static_cast<int>(std::lround(c[1])),
                           static_cast<int>(std::lround(c[2])), static_cast<int>(std::lround(c[3]))},
            .radius = static_cast<int>(std::lround(shape->value(SurfaceMotion::Property::Radius)[0])),
        };
        // join: the flares lie outside the clip along the joined edge; the blur box takes them in.
        const auto& join = shape->value(SurfaceMotion::Property::Join);
        const int edge = static_cast<int>(std::lround(join[0]));
        const int flare = static_cast<int>(std::lround(join[1]));
        const double rotation = shape->value(SurfaceMotion::Property::Rotation)[0];
        if (rotation == 0.0 && edge >= 1 && edge <= 4 && flare > 0) {
          rounded.joinEdge = edge;
          rounded.flare = flare;
          if (edge == 1 || edge == 3) {
            rounded.box.x -= flare;
            rounded.box.width += 2 * flare;
          } else {
            rounded.box.y -= flare;
            rounded.box.height += 2 * flare;
          }
        }
        const auto& corners = shape->value(SurfaceMotion::Property::Corners);
        if (rotation == 0.0 && std::ranges::any_of(corners, [](double r) { return std::lround(r) != 0; })) {
          rounded.corners = std::array<int, 4>{};
          std::ranges::transform(corners, rounded.corners->begin(), [](double r) {
            return static_cast<int>(std::lround(r));
          });
          rounded.flareAcross = join[2] >= 0.5;
          rounded.joinEdge = 0;
          rounded.flare = 0;
          rounded.box = flaredBox(
              wlr_box{static_cast<int>(std::lround(c[0])), static_cast<int>(std::lround(c[1])),
                      static_cast<int>(std::lround(c[2])), static_cast<int>(std::lround(c[3]))},
              *rounded.corners, rounded.flareAcross
          );
        }
        if (rounded.flare == 0 && !rounded.corners) {
          rounded.exact = wlr_fbox{c[0], c[1], c[2], c[3]};
          rounded.exactRadius = shape->value(SurfaceMotion::Property::Radius)[0];
          if (rotation != 0.0) {
            rounded.rotation = rotation;
            rounded.box = SurfaceBlur::rotatedBounds(*rounded.exact, rotation);
          }
        }
        shapes.push_back(rounded);
        const auto role = readRoleGlass(*shape);
        const DskGlass glass = role ? DskGlass{} : readDskGlass(*state, *shape);
        m_shapeMaterials.push_back(ShapeMaterial{
            .source = source,
            .identity = shape->identity,
            .node = m_shapeMaterials.size(),
            .glass = glass,
            .role = role,
            .look = role ? std::optional(roleLook(*role, m_inks.shown(shape->identity)))
                         : materialLook(glass, false, static_cast<float>(std::min(c[2], c[3]))),
            .opacity = static_cast<float>(shapeOpacity(*state, *shape)),
            .solo = rounded.rotation != 0.0 || shape->value(SurfaceMotion::Property::Solo)[0] >= 0.5,
        });
      }
    }
    // Client glass (dsk shapes or a blur region) can sit over windows, so it blurs the live content behind it, not the
    // cached wallpaper blur, unless a layer rule sets blur_optimized.
    if (!shapes.empty() || ((region != nullptr || clipGlass) && m_rule.blur.value_or(true))) {
      options.optimized = m_rule.optimized.value_or(false);
    }
    if (!shapes.empty()) {
      const auto scaled = [motionScale](int v) { return static_cast<int>(std::lround(v * motionScale)); };
      for (RoundedShape& shape : shapes) {
        wlr_box shapeClip{
            nodeBox.x + scaled(shape.box.x), nodeBox.y + scaled(shape.box.y), scaled(shape.box.width),
            scaled(shape.box.height)
        };
        std::optional<wlr_fbox> exact{};
        if (shape.exact.has_value()) {
          // The whole pixels that hold the exact shape: its edge moves by fractions inside them.
          // The scene draws the buffer into the whole-pixel nodeBox, so the shape scales by that size, not motionScale.
          const double sx = box.width > 0 ? static_cast<double>(nodeBox.width) / box.width : motionScale;
          const double sy = box.height > 0 ? static_cast<double>(nodeBox.height) / box.height : motionScale;
          exact = wlr_fbox{nodeBox.x + shape.exact->x * sx, nodeBox.y + shape.exact->y * sy, shape.exact->width * sx,
                           shape.exact->height * sy};
          shapeClip = SurfaceBlur::rotatedBounds(*exact, shape.rotation);
        }
        wlr_box cut = shapeClip;
        // The surface clip still cuts every shape (a slide under a fixed clip).
        if (dskClip && !wlr_box_intersection(&cut, &shapeClip, &*dskClip)) {
          cut = wlr_box{dskClip->x, dskClip->y, 0, 0};
        }
        // A cut shape is no longer the exact one, except a rotated one or role glass: its outline masks it and the cut box
        // clips it, so the edge light stays on the shape's own edge.
        const bool outlined = shape.rotation != 0.0 || m_shapeMaterials[shapeClips.size()].look.has_value();
        shape.exact = exact.has_value() && (outlined || wlr_box_equal(&cut, &shapeClip)) ? exact : std::nullopt;
        shapeClips.push_back(cut);
      }
      const auto same = [this](std::size_t a, std::size_t b) {
        const ShapeMaterial& x = m_shapeMaterials[a];
        const ShapeMaterial& y = m_shapeMaterials[b];
        return (x.glass.liquid > 0.0F || x.role) && !x.solo && !y.solo && x.glass == y.glass && x.role == y.role
            && (!x.role || x.look == y.look);
      };
      if (switcher) {
        merges.resize(shapes.size());
        mergedInto.resize(shapes.size());
      } else {
        groupMergedShapes(shapes, shapeClips, motionScale, mergeReach, same, merges, mergedInto);
      }
      for (std::size_t i = 0; i < m_shapeMaterials.size(); ++i) {
        m_shapeMaterials[i].node = mergedInto[i].value_or(i);
      }
      for (std::size_t i = 0; i < shapes.size(); ++i) {
        if (merges[i].size() >= 2) {
          wlr_box bounds = merges[i].front().box;
          for (const SurfaceBlur::MergedShape& member : merges[i]) {
            const int right = std::max(bounds.x + bounds.width, member.box.x + member.box.width);
            const int bottom = std::max(bounds.y + bounds.height, member.box.y + member.box.height);
            bounds.x = std::min(bounds.x, member.box.x);
            bounds.y = std::min(bounds.y, member.box.y);
            bounds.width = right - bounds.x;
            bounds.height = bottom - bounds.y;
          }
          shapeClips[i] = bounds;
        }
        // Keep the outer coverage pixel when the output rounds a logical edge inward.
        if (merges[i].size() >= 2 || (shapes[i].exact && shapes[i].exactRadius > 0.0)) {
          const wlr_box& b = shapeClips[i];
          const wlr_box expanded{b.x - 1, b.y - 1, b.width + 2, b.height + 2};
          wlr_box_intersection(&shapeClips[i], &expanded, dskClip ? &*dskClip : &nodeBox);
        }
      }
      if (switcher && shapes.size() > 1) {
        glassOcclusion.resize(shapes.size());
        pixman_region32_t covered;
        pixman_region32_init(&covered);
        std::vector<pixman_box32_t> bands;
        for (std::size_t i = shapes.size(); i-- > 0;) {
          pixman_region32_init(&glassOcclusion[i]);
          // Output geometry bounds the work; don't rasterise an arbitrarily large client shape off-screen.
          wlr_box bounds{};
          if (!wlr_box_intersection(&bounds, &shapeClips[i], &nodeBox)) {
            continue;
          }
          pixman_region32_intersect_rect(&glassOcclusion[i], &covered, bounds.x, bounds.y, bounds.width, bounds.height);
          const RoundedShape& shape = shapes[i];
          if (i > 0 && shape.exact && shape.rotation == 0.0) {
            bands.clear();
            roundedGlassInterior(
                *shape.exact, shape.exactRadius * motionScale, Tokens::radiusSmoothing, m_shapeMaterials[i].opacity,
                bounds, [&bands](int x, int y, int w, int h) { bands.push_back({x, y, x + w, y + h}); }
            );
            pixman_region32_t card;
            pixman_region32_init_rects(&card, bands.data(), static_cast<int>(bands.size()));
            pixman_region32_union(&covered, &covered, &card);
            pixman_region32_fini(&card);
          }
        }
        pixman_region32_fini(&covered);
      }
      clip = shapeClips.front();
      corners = merges.front().size() >= 2 ? corner_radii_all(0)
                                           : shapeCorners(shapes.front(), motionScale, kBlurCornerSlack);
      region = nullptr;
      options.enabled = true;
      options.ignoreAlpha = 0.0F;
      const ShapeMaterial& first = m_shapeMaterials.front();
      m_glass = first.glass;
      frontInkFollows = inkFollows(first.role);
      look = first.look;
      applyDskGlass(m_blur, m_glass, look);
    } else if (m_rule.blur.value_or(true) && dskClip
               && (clipGlass || (region != nullptr && dskClipRounded && pixman_region32_not_empty(region)))) {
      // The clip and its corner radius are the exact shape; a client region is a pixel staircase that shows past the
      // anti-aliased corner.
      region = nullptr;
      clip = dskClip;
      options.enabled = true;
    } else if (region != nullptr && m_rule.blur.value_or(true)) {
      shapes = roundedShapesOf(region, &rest);
      if (!shapes.empty() && pixman_region32_not_empty(&rest)) {
        // Only the unreadable groups stay a region (its glass rim spans their extents, not the whole surface); every
        // shape gets its own blur.
        const auto scaled = [motionScale](int v) { return static_cast<int>(std::lround(v * motionScale)); };
        for (const RoundedShape& shape : shapes) {
          shapeClips.push_back(wlr_box{
              nodeBox.x + scaled(shape.box.x), nodeBox.y + scaled(shape.box.y), scaled(shape.box.width),
              scaled(shape.box.height)
          });
        }
        region = &rest;
        firstShapeBlur = 0;
      } else if (!shapes.empty()) {
        const auto scaled = [motionScale](int v) { return static_cast<int>(std::lround(v * motionScale)); };
        for (const RoundedShape& shape : shapes) {
          shapeClips.push_back(wlr_box{
              nodeBox.x + scaled(shape.box.x), nodeBox.y + scaled(shape.box.y), scaled(shape.box.width),
              scaled(shape.box.height)
          });
        }
        clip = shapeClips.front();
        corners = shapeCorners(shapes.front(), motionScale, kBlurCornerSlack);
        region = nullptr;
      } else if (!pixman_region32_not_empty(region)) {
        // The blur keeps the full surface box: the alpha mask is stretched over the blur node, so a node shrunk to
        // the region extents would misalign it. The region clips the blur instead.
        clip = wlr_box{0, 0, 0, 0};
      }
      options.enabled = true;
      if (dskClip) {
        const auto cut = [&dskClip](wlr_box& box) {
          wlr_box out{};
          if (!wlr_box_intersection(&out, &box, &*dskClip)) {
            out = wlr_box{dskClip->x, dskClip->y, 0, 0};
          }
          box = out;
        };
        if (!clip) {
          clip = dskClip;
        } else if (clip->width > 0) {
          cut(*clip);
        }
        for (wlr_box& shapeClip : shapeClips) {
          cut(shapeClip);
        }
      }
    } else {
      region = nullptr;
      clip = dskClip;
    }
    pixman_region32_t scaledRegion;
    pixman_region32_init(&scaledRegion);
    if (region != nullptr && motionScale != 1.0) {
      int count = 0;
      const pixman_box32_t* rects = pixman_region32_rectangles(region, &count);
      std::vector<pixman_box32_t> scaled(static_cast<std::size_t>(count));
      for (int i = 0; i < count; ++i) {
        scaled[static_cast<std::size_t>(i)] = {
            static_cast<int32_t>(std::lround(rects[i].x1 * motionScale)),
            static_cast<int32_t>(std::lround(rects[i].y1 * motionScale)),
            static_cast<int32_t>(std::lround(rects[i].x2 * motionScale)),
            static_cast<int32_t>(std::lround(rects[i].y2 * motionScale)),
        };
      }
      pixman_region32_fini(&scaledRegion);
      pixman_region32_init_rects(&scaledRegion, scaled.data(), count);
      region = &scaledRegion;
    }
    m_nodeArea.assign(m_shapeBlurs.size() + 1, 0);
    m_nodeLuminance.resize(m_nodeArea.size());
    m_nodeArea[0] = clip ? sampledArea(firstShapeBlur == 1 && !shapes.empty() ? &shapes.front() : nullptr, *clip)
                         : nodeBox.width * nodeBox.height;
    if (firstShapeBlur == 1) {
      m_nodeArea[0] = uncoveredArea(m_nodeArea[0], 0);
      if (m_nodeArea[0] == 0) {
        m_nodeLuminance[0].reset();
      }
    }
    m_blurOpacity = firstShapeBlur == 1 && !m_shapeMaterials.empty() ? m_shapeMaterials.front().opacity : 1.0F;
    m_blur.setAlpha(m_glassAlpha * m_blurOpacity);
    m_blur.setMerge(merges.empty() ? std::vector<SurfaceBlur::MergedShape>{} : merges.front(), mergeReach);
    m_blur.setContentScale(static_cast<float>(motionScale));
    m_blur.setFlareAcross(firstShapeBlur == 1 && !shapes.empty() && shapes.front().flareAcross);
    m_blur.setExactShape(
        firstShapeBlur == 1 && !shapes.empty() && clip ? shapes.front().exact : std::nullopt,
        static_cast<float>(!shapes.empty() ? shapes.front().exactRadius * motionScale : 0.0),
        static_cast<float>(!shapes.empty() ? shapes.front().rotation : 0.0)
    );
    // set_backdrop_probe (v21): a surface with no blur of its own still measures the backdrop under it, drawing
    // nothing; the probe reads the clip box, so the whole surface stands in for a missing clip.
    const bool probe = state != nullptr && state->probe;
    m_blur.setProbe(probe);
    m_shapeProbes.resize(probe && state->version >= 28 ? m_shapeMaterials.size() : 0);
    for (std::size_t i = 0; i < m_shapeProbes.size(); ++i) {
      auto& target = m_shapeProbes[i];
      const auto identity = state->shapes[m_shapeMaterials[i].source]->identity;
      const auto node = mergedInto[i].value_or(i);
      if (target.identity != identity || target.node != node) {
        target = {.identity = identity, .node = node, .stream = {}};
        // A reused blur node can still have the previous shape's readback in flight.
        if (i < m_nodeLuminance.size()) {
          m_nodeLuminance[i].reset();
          (i == 0 ? m_blur : m_shapeBlurs[i - 1]).setBackdropSampling(false);
        }
      }
    }
    m_blur.setBackdropSampling(
        probe || frontInkFollows || m_glass.seeThrough() || (m_glass.tint[3] > 0.0F && m_glass.tint[3] < 1.0F)
    );
    if (probe && !clip) {
      clip = nodeBox;
      m_nodeArea[0] = nodeBox.width * nodeBox.height;
    }
    if (!probe) {
      m_luminance = {};
    } else if (!options.enabled.value_or(false) && state->probeRect && clip) {
      // Clip the probe without changing the surface's drawing or input. First bound the
      // client rectangle in local space, using wide arithmetic for the far edges.
      const wlr_box& requested = *state->probeRect;
      const int x1 = std::clamp(requested.x, 0, box.width);
      const int y1 = std::clamp(requested.y, 0, box.height);
      const int x2 = static_cast<int>(std::clamp<int64_t>(int64_t{requested.x} + requested.width, 0, box.width));
      const int y2 = static_cast<int>(std::clamp<int64_t>(int64_t{requested.y} + requested.height, 0, box.height));
      const auto scale = [motionScale](int px) { return static_cast<int>(std::lround(px * motionScale)); };
      const wlr_box bounded{
          nodeBox.x + scale(x1), nodeBox.y + scale(y1), scale(x2) - scale(x1), scale(y2) - scale(y1)
      };
      wlr_box intersection;
      if (x1 < x2 && y1 < y2 && wlr_box_intersection(&intersection, &bounded, &*clip)) {
        clip = intersection;
        m_nodeArea[0] = intersection.width * intersection.height;
      }
    }
    m_blur.update(
        m_scene->tree, m_layerSurface->surface, nodeBox, box, corners, clip ? &*clip : nullptr, options, 1.0F, nullptr,
        region, glassOcclusion.empty() ? nullptr : &glassOcclusion.front()
    );
    m_glassMask.update(m_scene->tree, m_layerSurface->surface, state);
    pixman_region32_fini(&scaledRegion);
    pixman_region32_fini(&rest);
    if (m_shapeBlurs.size() + firstShapeBlur < shapes.size()) {
      m_shapeBlurs.resize(shapes.size() - firstShapeBlur);
    }
    m_nodeArea.resize(m_shapeBlurs.size() + 1, 0);
    m_nodeLuminance.resize(m_nodeArea.size());
    m_shapeBlurOpacity.resize(m_shapeBlurs.size(), 1.0F);
    for (std::size_t i = 0; i < m_shapeBlurs.size(); ++i) {
      SurfaceBlur& blur = m_shapeBlurs[i];
      const std::size_t shape = i + firstShapeBlur;
      if (shape >= shapes.size() || (shape < mergedInto.size() && mergedInto[shape])) {
        blur.setBackdropSampling(false);
        m_nodeArea[i + 1] = 0;
        m_nodeLuminance[i + 1].reset();
        blur.hide();
        continue;
      }
      const ShapeMaterial* material = shape < m_shapeMaterials.size() ? &m_shapeMaterials[shape] : nullptr;
      const float liquid = material != nullptr ? material->glass.liquid : m_glass.liquid;
      const float rim = material != nullptr ? material->glass.rim : m_glass.rim;
      const float tintAlpha = material != nullptr ? material->glass.tint[3] : m_glass.tint[3];
      const bool sampling = liquid > 0.0F || rim > 0.0F || (tintAlpha > 0.0F && tintAlpha < 1.0F)
          || (material != nullptr && inkFollows(material->role));
      blur.setBackdropSampling(sampling);
      m_nodeArea[i + 1] = sampling ? uncoveredArea(sampledArea(&shapes[shape], shapeClips[shape]), shape) : 0;
      if (m_nodeArea[i + 1] == 0) {
        m_nodeLuminance[i + 1].reset();
      }
      const bool merged = shape < merges.size() && merges[shape].size() >= 2;
      blur.setMerge(merged ? merges[shape] : std::vector<SurfaceBlur::MergedShape>{}, mergeReach);
      const bool own = shape < m_shapeMaterials.size();
      applyDskGlass(blur, own ? m_shapeMaterials[shape].glass : m_glass, own ? m_shapeMaterials[shape].look : look);
      blur.setFade(m_blurFade);
      m_shapeBlurOpacity[i] = own ? m_shapeMaterials[shape].opacity : 1.0F;
      blur.setAlpha(m_glassAlpha * m_shapeBlurOpacity[i]);
      blur.setContentScale(static_cast<float>(motionScale));
      blur.setFlareAcross(shapes[shape].flareAcross);
      blur.setExactShape(
          shapes[shape].exact, static_cast<float>(shapes[shape].exactRadius * motionScale),
          static_cast<float>(shapes[shape].rotation)
      );
      blur.update(
          m_scene->tree, m_layerSurface->surface, nodeBox, box,
          merged ? corner_radii_all(0) : shapeCorners(shapes[shape], motionScale, kBlurCornerSlack), &shapeClips[shape],
          options, 1.0F, nullptr, nullptr, glassOcclusion.empty() ? nullptr : &glassOcclusion[shape]
      );
    }
    // A glass that already samples may see no new sample after the probe turns on.
    if (probe && !m_luminance.sent && m_density.measured()) {
      sendLuminance(false);
    }
    for (auto& covered : glassOcclusion) {
      pixman_region32_fini(&covered);
    }
    // Shapes draw in creation order (dsk_surface_v1.get_shape), the first lowest; a new blur node starts at the bottom.
    wlr_scene_node* below = m_blur.sceneNode();
    for (const SurfaceBlur& blur : m_shapeBlurs) {
      wlr_scene_node* node = blur.sceneNode();
      if (node == nullptr) {
        continue;
      }
      if (below != nullptr) {
        wlr_scene_node_place_above(node, below);
      }
      below = node;
    }
    applyInks();
    // A tint change can switch the tint's tone, which changes the density target; before the first sample there is none.
    densityChanged(m_density.retint(m_glass));
  }

  void LayerSurface::applyConfig() {
    m_rule = resolveLayerRules(
        config(), ruleText(m_layerSurface->namespace_), layerOf(m_layerSurface->current.layer), m_server->uptimeMs()
    );
    updateBlur();
  }

  void LayerSurface::refreshStartupRuleEffects() {
    m_rule = resolveLayerRules(
        config(), ruleText(m_layerSurface->namespace_), layerOf(m_layerSurface->current.layer), m_server->uptimeMs()
    );
    if (m_mapped) {
      updateBlur();
    }
  }

  void LayerSurface::onMap(wl_listener* listener, void* /*data*/) {
    LayerSurface* self;
    self = wl_container_of(listener, self, m_map);
    self->handleMap();
  }

  void LayerSurface::onUnmap(wl_listener* listener, void* /*data*/) {
    LayerSurface* self;
    self = wl_container_of(listener, self, m_unmap);
    self->handleUnmap();
  }

  void LayerSurface::onCommit(wl_listener* listener, void* /*data*/) {
    LayerSurface* self;
    self = wl_container_of(listener, self, m_commit);
    self->handleCommit();
  }

  void LayerSurface::onDestroy(wl_listener* listener, void* /*data*/) {
    LayerSurface* self;
    self = wl_container_of(listener, self, m_destroy);
    self->handleDestroy();
  }

  void LayerSurface::onNewPopup(wl_listener* listener, void* data) {
    LayerSurface* self;
    self = wl_container_of(listener, self, m_newPopup);
    self->handleNewPopup(data);
  }

  void LayerSurface::handleMap() {
    m_mapped = true;
    syncPopupTree();
    m_server->layerSurfaceMapped();
    m_server->scheduleIpcLayersEvent();
    m_server->updateIdleInhibit();
    if (Output* out = output()) {
      out->markDirty(Dirty::LayerArrange);
      if (m_layerSurface->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND) {
        out->backgroundMapped();
      }
    }
    // Protocol requires focus for exclusive. On-demand layers also take it as they map: launchers,
    // quick terminals and panels expect the keyboard right away.
    // A click or a focus action moves focus off them again, unlike an exclusive layer.
    // Over a fullscreen window an on-demand layer waits for a click, so a game overlay never takes the game's keys.
    const Output* out = output();
    if (exclusiveKeyboard() || (acceptsKeyboard() && (out == nullptr || !out->hasFullscreenView()))) {
      focus();
    }
    updateBlur();
    notifyDesktopStack();

    const auto& animation = config().animation;
    const auto& layers = animation.layers;
    if (animation.enabled && layers.enabled) {
      m_fade.snap(0.0);
      applyFadeAlpha();
      m_fade.retarget(1.0, layers.durationMs, layers.curve);
      if (Output* out = output()) {
        out->requestFrame();
      }
    } else {
      m_fade.snap(1.0);
      applyFadeAlpha();
    }
  }

  void LayerSurface::handleUnmap() {
    // Snapshot before any other unmap bookkeeping runs: the live buffer is still valid here.
    beginCloseAnimation(m_scene->tree);
    beginCloseAnimation(m_popupTree);
    wlr_scene_node_clear_animations(&m_scene->tree->node);
    wlr_scene_node_clear_animations(&m_popupTree->node);
    const bool hadFocus = hasKeyboardFocus();
    m_mapped = false;
    syncPopupTree();
    m_server->scheduleIpcLayersEvent();
    m_server->updateIdleInhibit();
    m_blur.hide();
    m_glassMask.hide();
    for (SurfaceBlur& blur : m_shapeBlurs) {
      blur.hide();
    }
    m_density.reset();
    m_inks.reset();
    m_shapeProbes.clear();
    m_luminance = {};
    m_fade.snap(1.0);
    if (Output* out = output()) {
      out->markDirty(Dirty::LayerArrange);
    }
    notifyDesktopStack();
    if (hadFocus) {
      m_server->refocus();
    }
  }

  void LayerSurface::notifyDesktopStack() {
    const uint32_t layer = m_layerSurface->current.layer;
    if (layer != ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND && layer != ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM) {
      return;
    }
    if (Overview* overview = m_server->overview()) {
      overview->onDesktopLayerChanged(output());
    }
  }

  void LayerSurface::handleCommit() {
    updateBlur();
    // dsk_surface_v1 state applied on this commit: show set values now, and run the frame loop for animations.
    if (const DskSurfaceManager* dsk = m_server->dskSurfaces();
        dsk != nullptr && dsk->state(m_layerSurface->surface) != nullptr) {
      applyVisibleRegion();
      applySurfaceMotion();
      applyFadeAlpha();
      if (Output* out = hasActiveAnimations() ? output() : nullptr) {
        out->requestFrame();
      }
    }
    if (m_layerSurface->initial_commit) {
      if (Output* out = output()) {
        out->arrangeLayers();
        out->markDirty(Dirty::LayerArrange);
      }
      return;
    }

    applyBackgroundOpaqueRegion();

    if ((m_layerSurface->current.committed & WLR_LAYER_SURFACE_V1_STATE_LAYER) != 0) {
      m_rule = resolveLayerRules(
          config(), ruleText(m_layerSurface->namespace_), layerOf(m_layerSurface->current.layer), m_server->uptimeMs()
      );
      updateBlur();
      reparentToLayer(m_layerSurface->current.layer);
      notifyDesktopStack();
    }

    if ((m_layerSurface->current.committed
         & (WLR_LAYER_SURFACE_V1_STATE_KEYBOARD_INTERACTIVITY | WLR_LAYER_SURFACE_V1_STATE_LAYER))
        != 0) {
      if (exclusiveKeyboard()) {
        focus();
      } else if (hasKeyboardFocus() && !acceptsKeyboard()) {
        m_server->refocus();
      }
    }

    if (m_layerSurface->current.committed != 0) {
      if (Output* out = output()) {
        out->markDirty(Dirty::LayerArrange);
      }
    }
  }

  // The client promises no pixels outside its visible region: clipping the surface there keeps a tall, mostly clear
  // panel slot from costing a full redraw (and the overlay plane from covering it).
  void LayerSurface::applyVisibleRegion() {
    wlr_surface* surface = m_layerSurface->surface;
    const DskSurfaceManager::State& state = *m_server->dskSurfaces()->state(surface);
    if (!state.visibleRegion) {
      applySurfaceTreeShape(&m_scene->tree->node, surface, nullptr);
    } else {
      pixman_region32_t region;
      pixman_region32_init_rects(&region, state.visibleRegion->data(), static_cast<int>(state.visibleRegion->size()));
      applySurfaceTreeShape(&m_scene->tree->node, surface, &region);
      pixman_region32_fini(&region);
    }
    if (!state.contentRegion) {
      applySurfaceTreeContent(&m_scene->tree->node, surface, nullptr);
    } else {
      pixman_region32_t region;
      pixman_region32_init_rects(&region, state.contentRegion->data(), static_cast<int>(state.contentRegion->size()));
      applySurfaceTreeContent(&m_scene->tree->node, surface, &region);
      pixman_region32_fini(&region);
    }
  }

  // Client opaque regions are ignored in general (scene surface.c: a browser declared translucent pixels opaque). A
  // wallpaper has nothing of value beneath it, so its region is trusted: the output background under it is culled.
  void LayerSurface::applyBackgroundOpaqueRegion() {
    wlr_surface* surface = m_layerSurface->surface;
    const bool trusted = m_layerSurface->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND;
    struct Ctx {
      wlr_surface* surface;
      const pixman_region32_t* region;
    };
    pixman_region32_t empty;
    pixman_region32_init(&empty);
    Ctx ctx{surface, trusted ? &surface->opaque_region : &empty};
    wlr_scene_node_for_each_buffer(
        &m_scene->tree->node,
        [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* data) {
          const auto& ctx = *static_cast<Ctx*>(data);
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
          if (sceneSurface != nullptr && sceneSurface->surface == ctx.surface) {
            wlr_scene_buffer_set_opaque_region(buffer, ctx.region);
          }
        },
        &ctx
    );
    pixman_region32_fini(&empty);
  }

  void LayerSurface::grantAccess() {
    m_access = Access::Granted;
    if (Output* out = output()) {
      out->arrangeLayers();
    }
  }

  void LayerSurface::handleDestroy() {
    Server* server = m_server;
    const bool awaiting = awaitingAccess();
    const std::string app = std::move(m_sandboxApp);
    wlr_output* wlrOutput = m_layerSurface != nullptr ? m_layerSurface->output : nullptr;
    kLog.debug("destroy layer surface output={}", wlrOutput != nullptr ? wlrOutput->name : "(none)");

    wl_list_remove(&m_map.link);
    wl_list_remove(&m_unmap.link);
    wl_list_remove(&m_commit.link);
    wl_list_remove(&m_destroy.link);
    wl_list_remove(&m_newPopup.link);
    m_map.link.next = nullptr;
    m_unmap.link.next = nullptr;
    m_commit.link.next = nullptr;
    m_destroy.link.next = nullptr;
    m_newPopup.link.next = nullptr;

    // m_scene is already freed: wlr_scene_layer_surface_v1_create registers its own destroy listener on
    // m_layerSurface->events.destroy before ours, and that handler destroys the tree and frees the helper.
    m_scene = nullptr;
    if (m_layerSurface != nullptr) {
      m_layerSurface->data = nullptr;
    }
    // removeLayerSurface deletes this. Arrange after erase, never via this->m_server.
    server->removeLayerSurface(this, wlrOutput);
    if (awaiting) {
      server->layerShellRequestGone(app);
    }
  }

  void LayerSurface::handleNewPopup(void* data) {
    auto* popup = static_cast<wlr_xdg_popup*>(data);
    // The popup tree shares the surface origin and stacks above its shell layer's regular surfaces.
    wlr_scene_node_raise_to_top(&m_popupTree->node);
    new Popup(popup, m_popupTree, nullptr, m_server);
  }

} // namespace andromeda
