#include "view/presentation.h"

#include "settings/appearance_settings.h"
#include "view/presented_crop.h"

// clang-format off
#include <algorithm>
#include <array>
#include <cmath>
#include "wlr.h"
// clang-format on

extern "C" {
#include <wlr/util/transform.h>
}

namespace andromeda {

  namespace {
    constexpr std::array<float, 4> kOpaqueBlack{0.0F, 0.0F, 0.0F, 1.0F};
  } // namespace

  // Presented size
  void ViewPresentation::setSize(int width, int height) {
    m_width = width;
    m_height = height;
  }

  void ViewPresentation::track(int width, int height) {
    if (animating() || width <= 0 || height <= 0) {
      return;
    }
    m_width = width;
    m_height = height;
  }

  // Size animation
  bool ViewPresentation::targeting(int width, int height) const {
    return animating() && width == static_cast<int>(m_animW.target()) && height == static_cast<int>(m_animH.target());
  }

  void ViewPresentation::animateTo(int width, int height, int durationMs, const AnimationCurve& curve) {
    // A tween still presenting this size keeps its speed through the retarget; anything else starts from the size
    // shown.
    const auto restart = [](AnimatedValue& anim, int shown) {
      if (!anim.animating() || std::lround(anim.current()) != shown) {
        anim.snap(shown);
      }
    };
    restart(m_animW, m_width);
    m_animW.retarget(width, durationMs, curve);
    restart(m_animH, m_height);
    m_animH.retarget(height, durationMs, curve);
  }

  void ViewPresentation::settleTo(int width, int height, const SpringConfig& spring, std::array<double, 2> speed) {
    m_animW.snap(m_width);
    m_animW.settleSpring(width, spring, speed[0]);
    m_animH.snap(m_height);
    m_animH.settleSpring(height, spring, speed[1]);
  }

  std::array<double, 2> ViewPresentation::speed() const {
    return {m_animW.animating() ? m_animW.velocity() : 0.0, m_animH.animating() ? m_animH.velocity() : 0.0};
  }

  void ViewPresentation::snapTo(int width, int height) {
    m_animW.snap(width);
    m_animH.snap(height);
  }

  bool ViewPresentation::tick(double nowMsec) {
    const bool movedW = m_animW.tick(nowMsec);
    const bool movedH = m_animH.tick(nowMsec);
    // A carried-speed spring settles on its own solver; stop it once no pixel can change.
    static_cast<void>(m_animW.finishSpringTail(1.0));
    static_cast<void>(m_animH.finishSpringTail(1.0));
    if (!movedW && !movedH) {
      return false;
    }
    m_width = static_cast<int>(std::lround(m_animW.current()));
    m_height = static_cast<int>(std::lround(m_animH.current()));
    return true;
  }

  // Fullscreen
  void ViewPresentation::createBackdrop(wlr_scene_tree* parent) {
    m_backdrop = wlr_scene_rect_create(parent, 0, 0, colorSettings().backdrop.data());
    wlr_scene_rect_set_corner_radius(m_backdrop, 0);
    // Under an opaque client that fills the tile the backdrop is hidden; open and close effects capture the whole
    // view, where culling does not reach.
    wlr_scene_rect_set_skip_when_covered(m_backdrop, true);
    wlr_scene_node_lower_to_bottom(&m_backdrop->node);
    wlr_scene_node_set_enabled(&m_backdrop->node, false);
  }

  void ViewPresentation::setBackdropEnabled(bool enabled) {
    if (m_backdrop != nullptr) {
      wlr_scene_node_set_enabled(&m_backdrop->node, enabled);
    }
  }

  void ViewPresentation::setFullscreenOpaque(bool opaque) {
    m_fullscreenOpaque = opaque;
    setBackdropEnabled(m_fullscreenSized && m_fullscreenOpaque);
  }

  void ViewPresentation::setBackdropBox(int x, int y, int width, int height) {
    m_backdropBox = {.x = x, .y = y, .width = width, .height = height};
    placeBackdrop();
  }

  void ViewPresentation::setBackdropShift(int up) {
    m_backdropShift = up;
    placeBackdrop();
  }

  void ViewPresentation::placeBackdrop() {
    if (m_backdrop != nullptr) {
      wlr_scene_node_set_position(&m_backdrop->node, m_backdropBox.x, m_backdropBox.y + std::min(0, m_backdropShift));
      wlr_scene_rect_set_size(m_backdrop, m_backdropBox.width, m_backdropBox.height + std::abs(m_backdropShift));
    }
  }

  void ViewPresentation::reloadBackdropColor() {
    if (m_backdrop != nullptr) {
      wlr_scene_rect_set_color(m_backdrop, colorSettings().backdrop.data());
    }
  }

  void ViewPresentation::updateFullscreen(
      bool fullscreen, int tileWidth, int tileHeight, wlr_scene_node* surfaceNode, const wlr_box& geometry, bool settled
  ) {
    const bool validSize = tileWidth > 0 && tileHeight > 0;
    m_fullscreenSized = fullscreen && validSize;
    setBackdropEnabled(m_fullscreenSized && m_fullscreenOpaque);
    syncOverBlack(surfaceNode, settled);
    if (m_fullscreenSized) {
      setBackdropBox(0, 0, tileWidth, tileHeight);
      m_offsetX = fullscreenCenterOffset(tileWidth, geometry.width);
      m_offsetY = fullscreenCenterOffset(tileHeight, geometry.height);
      if (surfaceNode != nullptr) {
        // The wlroots xdg scene helper resets this to (-geo.x, -geo.y) on every
        // commit; our commit handler re-applies the centering offset afterwards.
        wlr_scene_node_set_position(surfaceNode, m_offsetX - geometry.x, m_offsetY - geometry.y);
      }
      m_contentCentered = m_offsetX != 0 || m_offsetY != 0;
      return;
    }
    m_offsetX = 0;
    m_offsetY = 0;
    if (!fullscreen && m_contentCentered) {
      if (surfaceNode != nullptr) {
        wlr_scene_node_set_position(surfaceNode, -geometry.x, -geometry.y);
      }
      m_contentCentered = false;
    }
  }

  void ViewPresentation::syncOverBlack(wlr_scene_node* surfaceNode, bool settled) {
    if (surfaceNode == nullptr) {
      return;
    }
    bool overBlack = settled && m_fullscreenSized && m_fullscreenOpaque && colorSettings().backdrop == kOpaqueBlack;
    wlr_scene_node_for_each_buffer(
        surfaceNode,
        [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* data) {
          const bool overBlack = *static_cast<bool*>(data);
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
          // Only the root surface sits straight on the backdrop; a subsurface below it would be overwritten.
          const bool root = sceneSurface != nullptr && wlr_subsurface_try_from_wlr_surface(sceneSurface->surface) == nullptr
              && wl_list_empty(&sceneSurface->surface->current.subsurfaces_below);
          wlr_scene_buffer_set_over_black(buffer, overBlack && root);
        },
        &overBlack
    );
  }

  namespace {
    // Every surface buffer under `node` of `root`'s subsurface tree, enabled or not: a 1:1 clip may have hidden a
    // subsurface that the presented scale brings back into view. Popups are not part of it.
    template <typename F> void forTreeSurfaceBuffers(wlr_scene_node* node, wlr_surface* root, F& apply) {
      if (node->type == WLR_SCENE_NODE_TREE) {
        wlr_scene_node* child = nullptr;
        wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
          forTreeSurfaceBuffers(child, root, apply);
        }
        return;
      }
      if (node->type != WLR_SCENE_NODE_BUFFER) {
        return;
      }
      wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
      wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
      if (sceneSurface == nullptr) {
        return;
      }
      for (wlr_surface* surface = sceneSurface->surface; surface != root;) {
        wlr_subsurface* subsurface = wlr_subsurface_try_from_wlr_surface(surface);
        if (subsurface == nullptr) {
          return;
        }
        surface = subsurface->parent;
      }
      apply(buffer, sceneSurface);
    }
  } // namespace

  // Buffer crop
  void ViewPresentation::applyCrop(
      wlr_scene_tree* tree, wlr_surface* surface, const wlr_box& geometry, const wlr_box& content,
      const wlr_box& surfaceClip, int shiftX, int shiftY, bool extend
  ) const {
    // The root surface's own tree: subsurface positions are relative to it.
    wlr_scene_node* rootTree = nullptr;
    auto findRoot = [&](wlr_scene_buffer* buffer, wlr_scene_surface* sceneSurface) {
      if (sceneSurface->surface == surface) {
        rootTree = &buffer->node.parent->node;
      }
    };
    forTreeSurfaceBuffers(&tree->node, surface, findRoot);
    if (rootTree == nullptr) {
      return;
    }
    int rootX = 0;
    int rootY = 0;
    wlr_scene_node_coords(rootTree, &rootX, &rootY);
    auto apply = [&](wlr_scene_buffer* buffer, wlr_scene_surface* sceneSurface) {
      wlr_fbox base{};
      wlr_surface_get_buffer_source_box(sceneSurface->surface, &base);
      // The crop runs along the surface's axes, which a buffer transform turns away from the buffer's.
      const wlr_surface_state& state = sceneSurface->surface->current;
      int bufferWidth = state.buffer_width;
      int bufferHeight = state.buffer_height;
      wlr_fbox_transform(&base, &base, state.transform, bufferWidth, bufferHeight);
      wlr_output_transform_coords(state.transform, &bufferWidth, &bufferHeight);
      // Geometry, content, and clip are in scene units, which differ from surface units when it is drawn scaled.
      int width = 0;
      int height = 0;
      wlr_scene_surface_get_size(sceneSurface, &width, &height);
      int x = 0;
      int y = 0;
      wlr_scene_node_coords(&buffer->node.parent->node, &x, &y);
      PresentedPiece piece =
          presentedPiece(base, geometry, content, surfaceClip, x - rootX, y - rootY, width, height, shiftX, shiftY, extend);
      wlr_fbox_transform(
          &piece.src, &piece.src, wlr_output_transform_invert(state.transform), bufferWidth, bufferHeight
      );
      if (piece.dest.width <= 0 || piece.dest.height <= 0) {
        wlr_scene_node_set_enabled(&buffer->node, false);
        return;
      }
      wlr_scene_node_set_enabled(&buffer->node, true);
      wlr_scene_node_set_position(&buffer->node, piece.dest.x - (x - rootX), piece.dest.y - (y - rootY));
      wlr_scene_buffer_set_source_box(buffer, &piece.src);
      wlr_scene_buffer_set_dest_size(buffer, piece.dest.width, piece.dest.height);
      wlr_scene_buffer_set_fill_box(buffer, &piece.fill);
    };
    forTreeSurfaceBuffers(&tree->node, surface, apply);
  }

  void ViewPresentation::resetCrop(wlr_scene_tree* tree, wlr_surface* surface) const {
    // applyCrop cropped the subsurfaces too, and one that commits the same size again would keep that crop.
    auto endCrop = [](wlr_scene_buffer* /*buffer*/, wlr_scene_surface* sceneSurface) {
      wlr_scene_surface_end_crop(sceneSurface);
    };
    forTreeSurfaceBuffers(&tree->node, surface, endCrop);
    wlr_scene_node_for_each_buffer(
        &tree->node,
        [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* data) {
          auto* target = static_cast<wlr_surface*>(data);
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
          if (sceneSurface == nullptr || sceneSurface->surface != target) {
            return;
          }
          wlr_scene_buffer_set_source_box(buffer, nullptr);
          wlr_scene_buffer_set_fill_box(buffer, nullptr);
          int width = 0;
          int height = 0;
          wlr_scene_surface_get_size(sceneSurface, &width, &height);
          wlr_scene_buffer_set_dest_size(buffer, width, height);
        },
        surface
    );
  }

} // namespace andromeda
