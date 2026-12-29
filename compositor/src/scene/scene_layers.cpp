#include "scene/scene_layers.h"

#include "config/config.h"
#include "wlr.h"

extern "C" {
#include <andromedafx/render/effect.h>
}

#include <optional>

namespace andromeda {

  namespace {
    // The box around every output, nullopt while no output has a size.
    std::optional<wlr_box> layoutBox(wlr_output_layout* layout) {
      wlr_box box{};
      wlr_output_layout_get_box(layout, nullptr, &box);
      if (box.width <= 0 || box.height <= 0) {
        return std::nullopt;
      }
      return box;
    }
  } // namespace

  void SceneLayers::create(wlr_scene& scene, wlr_output_layout& layout) {
    m_scene = &scene;
    m_layout = &layout;
    m_sceneLayout = wlr_scene_attach_output_layout(m_scene, m_layout);
    wlr_scene_set_background_color(m_scene, config().colors.backdrop.data());

    const auto tree = [this] { return wlr_scene_tree_create(&m_scene->tree); };
    m_backdrop = wlr_scene_rect_create(&m_scene->tree, 0, 0, config().colors.backdrop.data());
    wlr_scene_rect_set_corner_radius(m_backdrop, 0);
    m_shellLayers[ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND] = tree();
    m_shellLayers[ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM] = tree();
    m_blurCache = tree();
    m_desktopCover = tree();
    m_overviewBlur = tree();
    wlr_scene_node_set_enabled(&m_overviewBlur->node, false);
    m_windows = tree();
    m_scratchpads = tree();
    m_overviewCards = tree();
    wlr_scene_node_set_enabled(&m_overviewCards->node, false);
    m_drag = tree();
    m_shellLayers[ZWLR_LAYER_SHELL_V1_LAYER_TOP] = tree();
    m_desktopPopups = tree();
    m_fullscreen = tree();
    m_raisedScratchpads = tree();
    m_pinned = tree();
    m_xwaylandUnmanaged = tree();
    m_snapAssist = tree();
    m_snapFlyout = tree();
    m_shellLayers[ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY] = tree();
    m_dragIcon = tree();
    m_imPopup = tree();
    m_banner = tree();
    m_quitConfirm = tree();
    m_lock = tree();
    m_lockBlank = wlr_scene_rect_create(m_lock, 0, 0, config().colors.backdrop.data());
    wlr_scene_rect_set_corner_radius(m_lockBlank, 0);
    wlr_scene_node_set_enabled(&m_lockBlank->node, false);
    wlr_scene_node_set_enabled(&m_lock->node, false);
    m_heldFrame = tree();
    m_screenCorners = tree();
    m_still = tree();
    wlr_scene_node_lower_to_bottom(&m_backdrop->node);
  }

  wlr_scene_tree* SceneLayers::shellLayer(uint32_t layer) const {
    return m_shellLayers[layer < kShellLayers ? layer : uint32_t{ZWLR_LAYER_SHELL_V1_LAYER_TOP}];
  }

  void SceneLayers::raiseScreenCorners() const {
    if (m_screenCorners != nullptr) {
      wlr_scene_node_raise_to_top(&m_screenCorners->node);
    }
    if (m_still != nullptr) {
      wlr_scene_node_raise_to_top(&m_still->node);
    }
  }

  void SceneLayers::setEffectLight(bool present) {
    wlr_scene_tree* panels = m_shellLayers[ZWLR_LAYER_SHELL_V1_LAYER_TOP];
    if (present && m_effectLight == nullptr && panels != nullptr) {
      // Ring illumination stays below panels and pinned content, above dragged windows.
      m_effectLight = wlr_scene_tree_create(&m_scene->tree);
      wlr_scene_node_place_below(&m_effectLight->node, &panels->node);
      wlr_scene_node_set_enabled(&m_effectLight->node, !m_desktopAlone);
      wlr_scene_set_effect_light_layer(m_scene, m_effectLight);
    } else if (!present && m_effectLight != nullptr) {
      wlr_scene_set_effect_light_layer(m_scene, nullptr);
      wlr_scene_node_destroy(&m_effectLight->node);
      m_effectLight = nullptr;
    }
  }

  void SceneLayers::setDesktopAlone(bool alone) {
    if (m_desktopAlone == alone) {
      return;
    }
    m_desktopAlone = alone;
    for (wlr_scene_tree* tree :
         {m_windows, m_scratchpads, m_drag, m_effectLight, m_shellLayers[ZWLR_LAYER_SHELL_V1_LAYER_TOP], m_fullscreen,
          m_raisedScratchpads, m_pinned, m_xwaylandUnmanaged, m_snapAssist, m_snapFlyout}) {
      if (tree != nullptr) {
        wlr_scene_node_set_enabled(&tree->node, !alone);
      }
    }
  }

  void SceneLayers::updateBackdrop() const {
    const std::optional<wlr_box> box = layoutBox(m_layout);
    if (!box) {
      return;
    }
    wlr_scene_set_background_color(m_scene, config().colors.backdrop.data());
    wlr_scene_rect_set_color(m_backdrop, config().colors.backdrop.data());
    wlr_scene_rect_set_size(m_backdrop, box->width, box->height);
    wlr_scene_node_set_position(&m_backdrop->node, box->x, box->y);
  }

  void SceneLayers::updateLockBlank() const {
    const std::optional<wlr_box> box = layoutBox(m_layout);
    if (!box) {
      return;
    }
    auto color = config().colors.backdrop;
    color[3] = 1.0F;
    wlr_scene_rect_set_color(m_lockBlank, color.data());
    wlr_scene_rect_set_size(m_lockBlank, box->width, box->height);
    wlr_scene_node_set_position(&m_lockBlank->node, box->x, box->y);
  }

  void SceneLayers::coverWithLockBlank() const {
    constexpr int kCover = 1 << 25;
    wlr_scene_rect_set_size(m_lockBlank, kCover, kCover);
    wlr_scene_node_set_position(&m_lockBlank->node, -kCover / 2, -kCover / 2);
  }

  void SceneLayers::setLockBlankEnabled(bool enabled) const {
    wlr_scene_node_set_enabled(&m_lock->node, enabled);
    wlr_scene_node_set_enabled(&m_lockBlank->node, enabled);
    if (enabled) {
      raiseLock();
    }
  }

  void SceneLayers::hideLock() const { wlr_scene_node_set_enabled(&m_lock->node, false); }

  void SceneLayers::raiseLock() const {
    wlr_scene_node_raise_to_top(&m_lock->node);
    raiseScreenCorners();
  }

} // namespace andromeda
