#include "layer/layer_surface.h"
#include "model/layer_surfaces.h"
#include "scene/surface_shape.h"
#include "scene/rounded_glass_coverage.h"

#include "view/view.h"
#include "surface/background_effect.h"

#include "scene/effect_draw.h"
#include "scene/effect_registry.h"
extern "C" {
#include <andromedafx/render/effect.h>
}

#include <algorithm>

#include "config/config.h"
#include "config/resolve.h"
#include "design_tokens.h"
#include "core/animation_loop.h"
#include "core/dirty.h"
#include "core/log.h"
#include "core/session_state.h"
#include "model/activity_port.h"
#include "model/focus_port.h"
#include "model/model_context.h"
#include "model/model_events.h"
#include "model/output_policy_port.h"
#include "model/overview_port.h"
#include "output/output.h"
#include "output/screens.h"
#include "scene/border_rect.h"
#include "scene/buffer_copy.h"
#include "scene/scene_layers.h"
#include "scene/update_batch.h"
#include "surface/client_protocols.h"
#include "surface/dsk_surface.h"
#include "view/close_snapshots.h"
#include "view/popup.h"
#include "view/windows.h"
#include "workspace/workspace.h"
#include "wlr.h"

#include <algorithm>
#include <functional>
#include <ranges>
#include <array>
#include <cmath>
#include <vector>
#include <optional>
#include <cstdlib>

namespace andromeda {

  namespace {
    // The shell's tools around a fullscreen game (window-set-aside).
    constexpr std::string_view kGameViewNamespace = "andromeda-game-view";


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
    return static_cast<LayerSurface*>(LayerHost::fromSurface(surface));
  }

  LayerSurface::LayerSurface(const ModelContext& model, wlr_layer_surface_v1* layerSurface)
      : SceneNode(SceneNodeKind::LayerSurface), m_model(model), m_layerSurface(layerSurface) {
    if (m_layerSurface->output == nullptr) {
      m_layerSurface->output = m_model.screens.preferred();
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

    m_scene = wlr_scene_layer_surface_v1_create(homeTree(*out, layer), m_layerSurface);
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

    m_rule =
        resolveLayerRules(config(), ruleText(m_layerSurface->namespace_), layerOf(layer), m_model.animation.uptimeMs());
    m_scene->tree->node.data = sceneNodeData(this);
    m_layerSurface->data = static_cast<LayerHost*>(this);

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

    m_model.animation.add(*this);
    notifyOutputScale();
  }

  LayerSurface::~LayerSurface() {
    m_model.animation.remove(*this);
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
    if (m_fade.animating() || m_density.animating() || m_inks.animating() || m_glassMask.animating()) {
      return true;
    }
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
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
    if (const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get(); dsk != nullptr) {
      const DskSurfaceManager::State* state = dsk->state(m_layerSurface->surface);
      const auto shows = [&] { return state == nullptr || showsOnOutput(state->motion.value(SurfaceMotion::Property::Opacity)[0]); };
      const bool showedBefore = shows();
      const bool ticked = dsk->tick(m_layerSurface->surface, nowMsec);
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
    const bool maskTicked = m_glassMask.tick(nowMsec);
    const bool ticked = m_fade.tick(nowMsec);
    if (m_scene != nullptr) {
      bindAnimationEffect(&m_scene->tree->node, AnimationEvent::Layers, m_fade);
      bindAnimationEffect(&m_popupTree->node, AnimationEvent::Layers, m_fade);
    }
    if (!ticked) {
      return densityTicked || inksTicked || maskTicked;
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
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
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
    m_glassMask.setAlpha(alpha);
    m_blur.setAlpha(alpha * m_blurOpacity);
    for (std::size_t i = 0; i < m_shapeBlurs.size(); ++i) {
      m_shapeBlurs[i].setAlpha(alpha * (i < m_shapeBlurOpacity.size() ? m_shapeBlurOpacity[i] : 1.0F));
    }
    for (auto* tree : {m_scene->tree, m_popupTree}) {
      wlr_scene_node_set_surface_opacity(&tree->node, alpha);
    }
    if (alpha != m_surfaceAlpha) {
      m_surfaceAlpha = alpha;
      applySurfaceMotion();
    }
  }

  void LayerSurface::applyStroke(wlr_scene_tree* tree, const wlr_box* clip, int radius) {
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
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
    wlr_scene_node_set_position(&m_stroke->node, clip->x + kWidth + ring.box.x, clip->y + kWidth + ring.box.y);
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
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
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
    // Scale about the surface center, then the content cover, which only the buffers take: the clip, glass, stroke,
    // fills and shadows below stay where the surface is. The scene takes surface units per scene unit, the inverse of
    // the shown size. Input follows: wlr_scene_node_at reports surface-local coordinates through the same scale.
    const auto& clip = motion.value(Property::Clip);
    const CoverTransform cover = contentCoverTransform(clip, state->contentCover);
    const int baseX = static_cast<int>(std::lround(translate[0] + width * (1.0 - scale) / 2.0));
    const int baseY = static_cast<int>(std::lround(translate[1] + height * (1.0 - scale) / 2.0));
    const int coverX = static_cast<int>(std::lround(cover.x * scale));
    const int coverY = static_cast<int>(std::lround(cover.y * scale));
    wlr_scene_subsurface_tree_set_scale(&tree->node, 1.0 / (scale * cover.scale));
    wlr_scene_node_set_position(&tree->node, baseX + coverX, baseY + coverY);
    // The regions are cut at the shown size, so each step of a scale animation cuts them anew.
    applyVisibleRegion();

    // The protocol's clip is in surface-local px; the tree clip and corner box are in scene units.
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
    // The same box from the moved tree.
    const wlr_box treeBox{fillBox.x - coverX, fillBox.y - coverY, fillBox.width, fillBox.height};
    wlr_scene_tree_set_clip(tree, clipped ? &treeBox : nullptr);
    struct Corners {
      int radius;
      const wlr_box* box;
    } corners{stroked ? std::max(radius - 1, 0) : radius, clipped ? &treeBox : nullptr};
    wlr_scene_node_for_each_buffer(
        &tree->node,
        [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* data) {
          const auto* c = static_cast<const Corners*>(data);
          wlr_scene_buffer_set_corner_radius(buffer, c->radius);
          wlr_scene_buffer_set_corner_box(buffer, c->box);
        },
        &corners
    );
    const wlr_box ringBox{baseX + clipBox.x, baseY + clipBox.y, clipBox.width, clipBox.height};
    applyStroke(tree, clipped ? &ringBox : nullptr, radius);

    updateBlur();
    const double surfaceOpacity = std::clamp(motion.value(Property::Opacity)[0], 0.0, 1.0);
    // dsk_shape_v1 elevation: one shadow per shape, under its clip; it moves and fades with the surface.
    std::size_t shadowCount = 0;
    for (const SurfaceMotion* shapeMotion : state->shapes) {
      if (!castsShadow(*shapeMotion)) {
        continue;
      }
      if (m_shapeShadows.size() <= shadowCount) {
        m_shapeShadows.push_back(std::make_unique<SurfaceShadow>());
      }
      drawDskShapeShadow(
          *m_shapeShadows[shadowCount++], *shapeMotion, m_scene->tree, baseX, baseY, scale,
          static_cast<float>(surfaceOpacity * shapeOpacity(*state, *shapeMotion)), m_backdropLuminance
      );
    }
    for (std::size_t i = shadowCount; i < m_shapeShadows.size(); ++i) {
      m_shapeShadows[i]->hide();
    }
    // dsk_shape_v1 fill: a flat rounded rect over the glass and under the content; it fades with the surface.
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
      wlr_scene_node_set_position(&rect->node, baseX + px(c[0]), baseY + px(c[1]));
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
    m_shadow.update(m_scene->tree, shape.width, shape.height, 0, corners.radius, 0, baseX + shape.x, baseY + shape.y);
  }

  void LayerSurface::beginCloseAnimation(wlr_scene_tree* tree) {
    Output* out = output();
    const auto& animation = config().animation;
    const auto& layers = animation.layers;
    if (out == nullptr || m_scene == nullptr || !animation.enabled || !layers.enabled) {
      return;
    }

    const uint32_t layer = m_layerSurface->current.layer;
    wlr_scene_tree* parentTree = tree == m_popupTree ? out->layerPopupTree(layer) : homeTree(*out, layer);
    wlr_scene_tree* snap = wlr_scene_tree_create(parentTree);
    if (snap == nullptr) {
      return;
    }
    wlr_scene_node_set_position(&snap->node, tree->node.x, tree->node.y);
    wlr_scene_node_set_capture_excluded(&snap->node, wlr_scene_node_capture_excluded(&tree->node));

    if (copyShownBuffers(tree, snap, m_model.protocols.dskSurfaces.get()).empty()) {
      wlr_scene_node_destroy(&snap->node);
      return;
    }

    wlr_scene_node_copy_animations_for_snapshot(&snap->node, &tree->node);
    (void)m_model.windows.closeSnapshots().animate(
        out, snap, snap, {}, {},
        CloseStyle{
            .durationMs = layers.durationMs, .curve = layers.hideCurve, .style = "fade", .event = AnimationEvent::Layers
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

  bool LayerSurface::coveredByWindows() const {
    const Output* out = output();
    if (!m_mapped
        || m_scene == nullptr
        || out == nullptr
        || !out->wlr()->enabled
        || m_layerSurface->current.layer > ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM
        || m_surfaceAlpha <= 0.0F) {
      return false;
    }
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
    const DskSurfaceManager::State* state = dsk != nullptr ? dsk->state(m_layerSurface->surface) : nullptr;
    if (state != nullptr
        && state->visibleRegion
        && std::ranges::none_of(*state->visibleRegion, [](const pixman_box32_t& box) {
             return box.x2 > box.x1 && box.y2 > box.y1;
           })) {
      return false;
    }
    return !drawsOnOutput(&m_scene->tree->node) && (m_popupTree == nullptr || !drawsOnOutput(&m_popupTree->node));
  }

  bool LayerSurface::exclusiveKeyboard() const {
    // "Allow screen overlay?" is about what an app shows: it gets the keyboard when it is clicked, never by itself.
    return acceptsKeyboard()
        && m_sandboxApp.empty()
        && m_layerSurface->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
  }

  bool LayerSurface::acceptsKeyboard() const {
    if (!m_mapped || m_layerSurface == nullptr) {
      return false;
    }
    if (m_layerSurface->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_TOP) {
      if (Output* out = output(); out != nullptr && out->fullscreenViewShowing() != nullptr) {
        return false;
      }
    }
    const auto interactivity = m_layerSurface->current.keyboard_interactive;
    return interactivity == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE
        || interactivity == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND;
  }

  bool LayerSurface::hasKeyboardFocus() const {
    return m_layerSurface != nullptr && fromSurface(m_model.ports.focus->focusedSurface()) == this;
  }

  LayerSurface::Stacking LayerSurface::stacking() const {
    static constexpr std::array<std::string_view, 2> kStatus = {"andromeda-live-activity", "andromeda-notification"};
    const char* ns = m_layerSurface != nullptr ? m_layerSurface->namespace_ : nullptr;
    if (ns == nullptr) {
      return Stacking::Normal;
    }
    const std::string name = currentLayerNamespace(ns);
    if (name == "andromeda-screenshot-region" || name == "andromeda-screen-flash" || name == "andromeda-widget-edit") {
      return Stacking::Cover;
    }
    return name.starts_with("andromeda-bar-") || std::ranges::find(kStatus, name) != kStatus.end() ? Stacking::Status
                                                                                                    : Stacking::Normal;
  }

  bool LayerSurface::arrangesDesktop() const {
    return m_mapped
        && m_layerSurface != nullptr
        && m_sandboxApp.empty()
        && m_layerSurface->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM
        && stacking() == Stacking::Cover;
  }

  bool LayerSurface::desktopWidget() const {
    const char* ns = m_layerSurface != nullptr ? m_layerSurface->namespace_ : nullptr;
    return ns != nullptr && m_sandboxApp.empty() && currentLayerNamespace(ns).starts_with("andromeda-desktop-widget-");
  }

  wlr_scene_tree* LayerSurface::homeTree(const Output& out, uint32_t layer) const {
    const bool covers = stacking() == Stacking::Cover || (m_model.layers.desktopAlone() && desktopWidget());
    return layer == ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM && covers ? out.desktopCoverTree() : out.layerTree(layer);
  }

  void LayerSurface::returnHome() {
    Output* out = output();
    if (out == nullptr || m_scene == nullptr || m_liftedOn != nullptr) {
      return;
    }
    wlr_scene_node* node = &m_scene->tree->node;
    if (wlr_scene_tree* home = homeTree(*out, m_layerSurface->current.layer); node->parent != home) {
      wlr_scene_node_reparent(node, home);
    } else {
      wlr_scene_node_raise_to_top(node);
    }
  }

  void LayerSurface::raiseUnder(RaisedStack& raised) {
    if (m_scene == nullptr) {
      return;
    }
    for (wlr_scene_node* node : {&m_popupTree->node, &m_scene->tree->node}) {
      const auto [lowest, top] = raised.try_emplace(node->parent, node);
      if (top) {
        wlr_scene_node_raise_to_top(node);
      } else {
        wlr_scene_node_place_below(node, std::exchange(lowest->second, node));
      }
    }
  }

  void LayerSurface::reparentToLayer(Output* out, uint32_t layer) {
    // A lifted surface takes its new layer when it is lowered.
    if (out == nullptr || m_scene == nullptr || m_liftedOn != nullptr) {
      return;
    }
    wlr_scene_node_reparent(&m_popupTree->node, out->layerPopupTree(layer));
    wlr_scene_node_reparent(&m_scene->tree->node, homeTree(*out, layer));
    m_model.layerSurfaces.raiseStatus();
  }

  void LayerSurface::lift(Output& output, wlr_scene_tree* tree) {
    if (m_scene == nullptr) {
      return;
    }
    m_liftedOn = &output;
    wlr_scene_node_reparent(&m_scene->tree->node, tree);
    wlr_scene_node_reparent(&m_popupTree->node, tree);
  }

  void LayerSurface::lower() {
    if (Output* out = std::exchange(m_liftedOn, nullptr); out != nullptr) {
      reparentToLayer(out, m_layerSurface->current.layer);
    }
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
    if (m_model.session.locked() || !acceptsKeyboard()) {
      return;
    }

    wlr_seat* seat = m_model.ports.focus->seat();
    wlr_surface* surface = m_layerSurface->surface;
    // The last window stays activated under a layer: panels and overlays do not change which window is active.
    if (seat->keyboard_state.focused_surface == surface) {
      return;
    }

    // End any keyboard grab (e.g. xdg_popup) that would intercept the enter and block focus from reaching this layer
    // surface. Pointer/touch grabs remain intact so the popup stays visually mapped.
    wlr_seat_keyboard_end_grab(seat);

    // Give the layer seat keyboard focus so clients (e.g. Noctalia) receive Escape.
    m_model.ports.focus->layerTakesSeat();
    m_model.ports.focus->enterKeyboard(surface, KeyboardGrab::Respect);
    m_model.ports.outputPolicy->refreshOutputPolicies();
  }

  void LayerSurface::focusForPopupGrab() {
    if (m_model.session.locked() || !acceptsKeyboard() || hasKeyboardFocus()) {
      return;
    }
    if (const LayerSurface* exclusive = m_model.ports.focus->exclusiveKeyboardLayer();
        exclusive != nullptr && exclusive != this) {
      return;
    }

    // focus() would end the popup's keyboard grab, and wlroots answers that by dismissing the popup. Enter past it.
    m_model.ports.focus->layerTakesSeat();
    m_model.ports.focus->enterKeyboard(m_layerSurface->surface, KeyboardGrab::Bypass);
    m_model.ports.outputPolicy->refreshOutputPolicies();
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
    const BackgroundEffectManager* effects = m_model.protocols.backgroundEffects.get();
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
    if (const auto bright = m_look.poll(output())) {
      m_inks.choose(*bright);
      applyInks();
    }
    if (const auto bright = m_arrival.poll(output(), std::nullopt)) {
      m_inks.arrive(*bright);
      applyInks();
    }
    m_nodeLuminance.resize(m_shapeBlurs.size() + 1);
    bool sampled = false;
    int recheckMs = 0;
    const auto soonest = [&recheckMs](int ms) {
      recheckMs = ms > 0 && (recheckMs == 0 || ms < recheckMs) ? ms : recheckMs;
    };
    for (std::size_t i = 0; i <= m_shapeBlurs.size(); ++i) {
      SurfaceBlur& blur = i == 0 ? m_blur : m_shapeBlurs[i - 1];
      fx_backdrop_luminance sample{};
      if (blur.pollBackdrop(&sample)) {
        m_nodeLuminance[i] = sample;
        sampled = true;
      }
      soonest(blur.backdropPollMs());
    }
    double weighted = 0.0;
    double weightedLower = 0.0;
    double weightedUpper = 0.0;
    double area = 0.0;
    std::pair<float, float> range{1.0F, 0.0F};
    for (std::size_t i = 0; i < m_nodeLuminance.size() && i < m_nodeArea.size(); ++i) {
      if (m_nodeLuminance[i] && m_nodeArea[i] > 0) {
        const double nodeArea = m_nodeArea[i];
        range.first = std::min(range.first, m_nodeLuminance[i]->darkest);
        range.second = std::max(range.second, m_nodeLuminance[i]->brightest);
        weighted += static_cast<double>(m_nodeLuminance[i]->mean) * nodeArea;
        weightedLower += static_cast<double>(m_nodeLuminance[i]->lower) * nodeArea;
        weightedUpper += static_cast<double>(m_nodeLuminance[i]->upper) * nodeArea;
        area += nodeArea;
      }
    }
    if (sampled && area > 0.0) {
      m_backdropLuminance = static_cast<float>(weighted / area);
      m_backdropRange = range;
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
      const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
      const DskSurfaceManager::State* state = dsk != nullptr ? dsk->state(m_layerSurface->surface) : nullptr;
      if (m_density.measured() && state != nullptr && state->motion.settling()) {
        m_heldDensitySample = {darkest, brightest};
      } else {
        m_heldDensitySample.reset();
        densityChanged(m_density.sample(m_glass, darkest, brightest));
      }
    }
    soonest(m_glassMask.pollBackdrop(m_model.protocols.dskSurfaces.get(), m_layerSurface->surface));
    if (Output* out = output(); m_glassMask.animating() && out != nullptr) {
      out->requestFrame();
    }
    if (area > 0.0) {
      soonest(sendLuminance());
      soonest(measureInks(sampled));
    }
    return recheckMs;
  }

  void LayerSurface::lookBehind(OpeningLook& look, wlr_box box) {
    int x = 0;
    int y = 0;
    wlr_scene_node_coords(&m_scene->tree->node, &x, &y);
    box.x += x;
    box.y += y;
    look.start(output(), box);
  }

  void LayerSurface::syncInks(DskSurfaceManager::State* state) {
    m_role = state != nullptr ? readRoleGlass(state->motion) : std::nullopt;
    const wlr_surface_state& surface = m_layerSurface->surface->current;
    const RolePieces read = readRolePieces(state, {0, 0, surface.width, surface.height}, m_announced);
    Output* out = output();
    m_inks.sync(
        read.pieces, configInkRules(), out != nullptr ? &out->inkGroups() : nullptr,
        wl_resource_get_client(m_layerSurface->resource)
    );
    if (read.goesOnOver) {
      m_inks.choose(*read.goesOnOver);
    }
    // The first commit has no place on the output yet: handleCommit looks once it is arranged.
    if (m_inks.choosing() && !m_layerSurface->initial_commit) {
      lookBehind(m_look, read.opening);
    }
    m_opening = read.opening;
    const WorkspaceGroup* group = out != nullptr ? out->workspaceGroup() : nullptr;
    // While workspaces slide, the last frame shows another one there: the ink waits for the end of the slide.
    if (const auto seat = m_inks.takeArrival(); seat && (group == nullptr || !group->slideActive())) {
      const auto& [left, top, width, height] = *seat;
      m_arrival.reset();
      lookBehind(m_arrival, {
          static_cast<int>(std::floor(left)), static_cast<int>(std::floor(top)), static_cast<int>(std::ceil(width)),
          static_cast<int>(std::ceil(height)),
      });
    }
    if (m_inks.followsBackdrop() && group != nullptr && group->active() != nullptr) {
      m_inks.recall(group->active()->id(), true);
    }
  }

  int LayerSurface::measureInks(bool sampled) {
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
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
    if (m_inksRest && !sampled && !moving && active != nullptr && m_inksSampledOn == active->id()) {
      return 0;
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
    const auto now = std::chrono::steady_clock::now();
    m_inks.measure(moving, now, dueMs);
    applyInks();
    m_inksRest = !moving && dueMs == 0 && m_inks.rests(now);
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
      m_blur.setGlass(roleLook(*m_role, m_inks, 0));
    }
    for (std::size_t i = 0; i < m_shapeMaterials.size(); ++i) {
      ShapeMaterial& shape = m_shapeMaterials[i];
      if (!shape.role) {
        continue;
      }
      shape.look = roleLook(*shape.role, m_inks, shape.identity);
      if (shape.node == i && i <= m_shapeBlurs.size()) {
        (i == 0 ? m_blur : m_shapeBlurs[i - 1]).setGlass(shape.look);
      }
    }
    if (const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get()) {
      if (DskSurfaceManager::State* state = dsk->state(m_layerSurface->surface)) {
        state->openedOver = m_inks.openedOver();
      }
      for (const RoleInks::Change& change : m_inks.takeChanges()) {
        dsk->sendInk(m_layerSurface->surface, change.identity, change.ink, change.animate);
      }
    }
    if (Output* out = m_inks.animating() ? output() : nullptr) {
      out->requestTick();
    }
  }

  int LayerSurface::sendLuminance() {
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
    const DskSurfaceManager::State* state = dsk != nullptr ? dsk->state(m_layerSurface->surface) : nullptr;
    if (state == nullptr || !state->probe) {
      return 0;
    }
    // The surface or what lies behind it is in motion (its own dsk motion, as for the density, or a workspace slide).
    const Output* out = output();
    const WorkspaceGroup* group = out != nullptr ? out->workspaceGroup() : nullptr;
    const bool moving = state->motion.settling() || (group != nullptr && group->slideActive());
    int dueMs = 0;
    const auto now = std::chrono::steady_clock::now();
    const bool luminanceDue =
        adapt::due(m_luminance, m_backdropLuminance, Tokens::componentBarScrimInkFlip, moving, now, dueMs);
    // A range that comes with a change of ink waits for it: the old ink would answer with a veil the new one never needs.
    const bool inkWaits = !luminanceDue && m_luminance.flipSince.has_value();
    const auto [darkest, brightest] = m_backdropRange;
    if (!inkWaits && adapt::due(m_range, darkest, brightest, moving, now, dueMs)) {
      m_range.deliver(darkest, brightest);
      dsk->sendRange(m_layerSurface->surface, darkest, brightest);
    }
    if (luminanceDue) {
      m_luminance.deliver(m_backdropLuminance);
      dsk->sendLuminance(m_layerSurface->surface, m_backdropLuminance);
    }
    return dueMs;
  }

  void LayerSurface::densityChanged(bool glides) {
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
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
    m_inksRest = false;
    const wlr_box box{0, 0, m_layerSurface->surface->current.width, m_layerSurface->surface->current.height};
    SurfaceBlurOptions options = blurOptions();
    // A client blur region (ext-background-effect-v1) turns blur on unless a layer rule turns it off; the blur draws
    // only inside the region.
    std::optional<wlr_box> clip;
    const BackgroundEffectManager* effects = m_model.protocols.backgroundEffects.get();
    const pixman_region32_t* region = effects != nullptr ? effects->blurRegion(m_layerSurface->surface) : nullptr;
    // The blur is not under the surface tree, so a dsk_surface_v1 clip and its corners are applied here too.
    std::optional<wlr_box> dskClip;
    bool dskClipRounded = false;
    // The surface tree moves with the dsk translate; the blur node is its sibling, so it moves by the same offset.
    wlr_box nodeBox = box;
    fx_corner_radii corners = corner_radii_none();
    double motionScale = 1.0;
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
    DskSurfaceManager::State* state = dsk != nullptr ? dsk->state(m_layerSurface->surface) : nullptr;
    if (state != nullptr) {
      m_glass = readDskGlass(*state, state->motion);
    } else {
      // No dsk state: the client's last tint stays, as before its first dsk commit.
      m_glass = DskGlass{.tint = m_glass.tint};
    }
    syncInks(state);
    std::optional<GlassLook> look = m_role
        ? std::optional(roleLook(*m_role, m_inks, 0))
        : materialLook(m_glass, false, static_cast<float>(std::min(box.width, box.height)));
    // The glass whose backdrop decides an ink is measured, like glass with a tint density.
    const auto inkFollows = [](const std::optional<RoleGlass>& role) {
      return role && (glass::followsBackdrop(role->from) || glass::followsBackdrop(role->to));
    };
    bool frontInkFollows = inkFollows(m_role);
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
      for (const DskSurfaceManager::ShapeMotion* shape : state->shapes) {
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
            .identity = shape->identity,
            .node = m_shapeMaterials.size(),
            .glass = glass,
            .role = role,
            .look = role ? std::optional(roleLook(*role, m_inks, shape->identity))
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
    // Once per update: the scene redraws the glass for each value it gets, also when the last one is the old one again.
    applyDskGlass(m_blur, m_glass, look);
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
    m_nodeShape.resize(m_shapeMaterials.size());
    for (std::size_t i = 0; i < m_nodeShape.size(); ++i) {
      if (m_nodeShape[i] == m_shapeMaterials[i].identity) {
        continue;
      }
      m_nodeShape[i] = m_shapeMaterials[i].identity;
      // A reused blur node can still have the previous shape's readback in flight.
      if (i < m_nodeLuminance.size()) {
        m_nodeLuminance[i].reset();
        (i == 0 ? m_blur : m_shapeBlurs[i - 1]).setBackdropSampling(false);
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
      m_range = {};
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
    // A removed front starts to fade without damage of its own.
    if (Output* out = output(); m_glassMask.animating() && out != nullptr) {
      out->requestFrame();
    }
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
      sendLuminance();
    }
    for (auto& covered : glassOcclusion) {
      pixman_region32_fini(&covered);
    }
    // A surface with its picture on a subsurface below it has its glass over that picture.
    wlr_scene_tree* under = wl_list_empty(&m_layerSurface->surface->current.subsurfaces_below)
        ? nullptr
        : wlr_scene_subsurface_tree_get_glass_tree(&m_scene->tree->node);
    int dx = 0;
    int dy = 0;
    if (under != nullptr) {
      int x = 0;
      int y = 0;
      wlr_scene_node_coords(&m_scene->tree->node, &dx, &dy);
      wlr_scene_node_coords(&under->node, &x, &y);
      dx -= x;
      dy -= y;
    }
    m_blur.moveUnder(under != nullptr ? under : m_scene->tree, dx, dy);
    for (SurfaceBlur& blur : m_shapeBlurs) {
      blur.moveUnder(under != nullptr ? under : m_scene->tree, dx, dy);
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
        config(), ruleText(m_layerSurface->namespace_), layerOf(m_layerSurface->current.layer),
        m_model.animation.uptimeMs()
    );
    updateBlur();
  }

  void LayerSurface::refreshStartupRuleEffects() {
    m_rule = resolveLayerRules(
        config(), ruleText(m_layerSurface->namespace_), layerOf(m_layerSurface->current.layer),
        m_model.animation.uptimeMs()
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
    m_model.ports.events->layerSurfaceMapped();
    m_model.ports.events->layersChanged();
    m_model.ports.activity->updateIdleInhibit();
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
    // Nor does a sandboxed app's overlay take the user's.
    if (exclusiveKeyboard() || (acceptsKeyboard() && m_sandboxApp.empty() && (out == nullptr || out->fullscreenViewShowing() == nullptr))) {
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
    m_model.ports.events->layersChanged();
    m_model.ports.activity->updateIdleInhibit();
    m_blur.hide();
    m_glassMask.hide();
    for (SurfaceBlur& blur : m_shapeBlurs) {
      blur.hide();
    }
    m_density.reset();
    m_inks.reset();
    m_look.reset();
    m_arrival.reset();
    m_announced.reset();
    m_nodeShape.clear();
    m_luminance = {};
    m_range = {};
    m_fade.snap(1.0);
    if (Output* out = output()) {
      out->markDirty(Dirty::LayerArrange);
    }
    // The tools around a game: without them, a crashed shell included, the game has its whole display back.
    if (ruleText(m_layerSurface->namespace_) == kGameViewNamespace) {
      for (const auto& view : m_model.windows.all()) {
        if (view->aside() && view->currentOutput() == output()) {
          view->setAside(std::nullopt);
        }
      }
    }
    notifyDesktopStack();
    if (hadFocus) {
      m_model.ports.focus->refocus();
    }
  }

  void LayerSurface::notifyDesktopStack() {
    const uint32_t layer = m_layerSurface->current.layer;
    if (layer == ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND || layer == ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM) {
      m_model.ports.overview->onDesktopLayerChanged(output());
    }
    // Also for a surface that left the bottom layer.
    if (const bool alone = m_model.layerSurfaces.arrangesDesktop(); alone != m_model.layers.desktopAlone()) {
      m_model.layers.setDesktopAlone(alone);
      {
        const SceneUpdateBatch batch(m_model.layers.scene());
        m_model.layerSurfaces.restackBottom();
      }
      if (alone) {
        m_model.ports.overview->onDesktopAlone();
      }
      m_model.ports.outputPolicy->refreshOutputPolicies();
    }
  }

  void LayerSurface::handleCommit() {
    {
      // A panel is many glass and shadow nodes: one visibility pass for all of them.
      const SceneUpdateBatch batch(m_model.layers.scene());
      updateBlur();
      // dsk_surface_v1 state applied on this commit: show set values now, and run the frame loop for animations.
      if (const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
          dsk != nullptr && dsk->state(m_layerSurface->surface) != nullptr) {
        applySurfaceMotion();
        applyFadeAlpha();
        if (Output* out = hasActiveAnimations() ? output() : nullptr) {
          out->requestTick();
        }
      }
    }
    if (m_layerSurface->initial_commit) {
      if (Output* out = output()) {
        // Asks for no frame itself: the surface has nothing to show yet.
        out->arrangeLayers();
      }
      if (m_inks.choosing()) {
        lookBehind(m_look, m_opening);
      }
      applyInks();
      return;
    }

    applyBackgroundOpaqueRegion();

    if ((m_layerSurface->current.committed & WLR_LAYER_SURFACE_V1_STATE_LAYER) != 0) {
      m_rule = resolveLayerRules(
          config(), ruleText(m_layerSurface->namespace_), layerOf(m_layerSurface->current.layer),
          m_model.animation.uptimeMs()
      );
      updateBlur();
      reparentToLayer(output(), m_layerSurface->current.layer);
      notifyDesktopStack();
    }

    if ((m_layerSurface->current.committed
         & (WLR_LAYER_SURFACE_V1_STATE_KEYBOARD_INTERACTIVITY | WLR_LAYER_SURFACE_V1_STATE_LAYER))
        != 0) {
      if (exclusiveKeyboard()) {
        focus();
      } else if (hasKeyboardFocus() && !acceptsKeyboard()) {
        m_model.ports.focus->refocus();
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
    const DskSurfaceManager::State& state = *m_model.protocols.dskSurfaces->state(surface);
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
    const ModelContext& model = m_model;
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
    // removeLayerSurface deletes this: only locals are valid after it.
    model.ports.events->removeLayerSurface(this, wlrOutput);
    if (awaiting) {
      model.ports.events->layerShellRequestGone(app);
    }
  }

  void LayerSurface::handleNewPopup(void* data) {
    auto* popup = static_cast<wlr_xdg_popup*>(data);
    // The popup tree shares the surface origin and stacks above its shell layer's regular surfaces.
    wlr_scene_node_raise_to_top(&m_popupTree->node);
    new Popup(m_model, popup, m_popupTree, nullptr);
  }

  LayerSurfaces::LayerSurfaces() = default;

  LayerSurfaces::~LayerSurfaces() = default;

  void LayerSurfaces::add(std::unique_ptr<LayerSurface> surface) { m_surfaces.push_back(std::move(surface)); }

  void LayerSurfaces::remove(const LayerSurface* surface) {
    std::erase_if(m_surfaces, [surface](const std::unique_ptr<LayerSurface>& entry) { return entry.get() == surface; });
  }

  void LayerSurfaces::clear() { m_surfaces.clear(); }

  void LayerSurfaces::raiseStatus() {
    LayerSurface::RaisedStack raised;
    for (const auto rank : {LayerSurface::Stacking::Cover, LayerSurface::Stacking::Status}) {
      for (const auto& layer : m_surfaces | std::views::reverse) {
        if (layer->stacking() == rank) {
          layer->raiseUnder(raised);
        }
      }
    }
  }

  void LayerSurfaces::restackBottom() {
    for (const auto& layer : m_surfaces) {
      const wlr_layer_surface_v1* surface = layer->layerSurface();
      if (surface != nullptr && surface->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM) {
        layer->returnHome();
      }
    }
    raiseStatus();
  }

  bool LayerSurfaces::arrangesDesktop() const {
    return std::ranges::any_of(m_surfaces, [](const auto& layer) { return layer->arrangesDesktop(); });
  }

  void LayerSurfaces::refreshScales() {
    for (const auto& layer : m_surfaces) {
      layer->notifyOutputScale();
    }
  }

} // namespace andromeda
