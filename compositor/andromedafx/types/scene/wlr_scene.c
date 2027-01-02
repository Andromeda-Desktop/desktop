#include "andromedafx/types/wlr_scene.h"

#include "andromedafx/render/backdrop_probe.h"
#include "andromedafx/render/fx_renderer/fx_offscreen_buffers.h"
#include "andromedafx/render/fx_renderer/fx_renderer.h"
#include "andromedafx/render/pass.h"
#include "andromedafx/types/fx/blur_data.h"
#include "andromedafx/types/fx/clipped_region.h"
#include "design_tokens.glsl"
#include "render/color.h"
#include "render/fx_renderer/animation_history.h"
#include "render/fx_renderer/backdrop_probe.h"
#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/pass.h"
#include "render/tracy.h"
#include "types/format_view.h"
#include "types/fx/clipped_region.h"
#include "types/wlr_output.h"
#include "types/wlr_scene.h"
#include "util/array.h"
#include "util/env.h"
#include "util/matrix.h"
#include "util/time.h"

#include <assert.h>
#include <drm_fourcc.h>
#include <math.h>
#include <pixman.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/backend.h>
#include <wlr/backend/drm.h>
#include <wlr/config.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/render/swapchain.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_color_management_v1.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>
#include <wlr/util/transform.h>

#if WLR_HAS_XWAYLAND
#include <wlr/xwayland/xwayland.h>
#endif

#define DMABUF_FEEDBACK_DEBOUNCE_FRAMES 30
#define HIGHLIGHT_DAMAGE_FADEOUT_TIME 250

struct wlr_scene_tree* wlr_scene_tree_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_TREE);
  struct wlr_scene_tree* tree = wl_container_of(node, tree, node);
  return tree;
}

struct wlr_scene_rect* wlr_scene_rect_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_RECT);
  struct wlr_scene_rect* rect = wl_container_of(node, rect, node);
  return rect;
}

struct wlr_scene_border* wlr_scene_border_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_BORDER);
  struct wlr_scene_border* border = wl_container_of(node, border, node);
  return border;
}

struct wlr_scene_optimized_blur* wlr_scene_optimized_blur_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR);
  struct wlr_scene_optimized_blur* blur_node = wl_container_of(node, blur_node, node);
  return blur_node;
}

struct wlr_scene_buffer* wlr_scene_buffer_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_BUFFER);
  struct wlr_scene_buffer* buffer = wl_container_of(node, buffer, node);
  return buffer;
}

struct wlr_scene_shadow* wlr_scene_shadow_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_SHADOW);
  struct wlr_scene_shadow* shadow = wl_container_of(node, shadow, node);
  return shadow;
}

struct wlr_scene_blur* wlr_scene_blur_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_BLUR);
  struct wlr_scene_blur* blur = wl_container_of(node, blur, node);
  return blur;
}

struct wlr_scene* scene_node_get_root(struct wlr_scene_node* node) {
  struct wlr_scene_tree* tree;
  if (node->type == WLR_SCENE_NODE_TREE) {
    tree = wlr_scene_tree_from_node(node);
  } else {
    tree = node->parent;
  }

  while (tree->node.parent != NULL) {
    tree = tree->node.parent;
  }
  struct wlr_scene* scene = wl_container_of(tree, scene, tree);
  return scene;
}

static void scene_node_init(struct wlr_scene_node* node, enum wlr_scene_node_type type, struct wlr_scene_tree* parent) {
  *node = (struct wlr_scene_node){
      .type = type,
      .parent = parent,
      .enabled = true,
  };

  wl_list_init(&node->link);

  wl_signal_init(&node->events.destroy);
  pixman_region32_init(&node->visible);

  if (parent != NULL) {
    wl_list_insert(parent->children.prev, &node->link);
  }

  wlr_addon_set_init(&node->addons);
}

// Observe subtree changes without extending the node/tree structs shared with
// wlroots. Only roots with listeners allocate this addon.
struct scene_node_update_observer {
  struct wlr_addon addon;
  struct wl_signal update;
};

static void scene_node_update_observer_destroy(struct wlr_addon* addon) {
  struct scene_node_update_observer* observer = wl_container_of(addon, observer, addon);
  assert(wl_list_empty(&observer->update.listener_list));
  wlr_addon_finish(addon);
  free(observer);
}

static const struct wlr_addon_interface scene_node_update_observer_impl = {
    .name = "scene_node_update_observer",
    .destroy = scene_node_update_observer_destroy,
};

static struct scene_node_update_observer* scene_node_update_observer_get(struct wlr_scene_node* node) {
  struct wlr_addon* addon =
      wlr_addon_find(&node->addons, &scene_node_update_observer_impl, &scene_node_update_observer_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct scene_node_update_observer* observer = wl_container_of(addon, observer, addon);
  return observer;
}

bool wlr_scene_node_add_update_listener(struct wlr_scene_node* node, struct wl_listener* listener) {
  struct scene_node_update_observer* observer = scene_node_update_observer_get(node);
  if (observer == NULL) {
    observer = calloc(1, sizeof(*observer));
    if (observer == NULL) {
      return false;
    }
    wl_signal_init(&observer->update);
    wlr_addon_init(&observer->addon, &node->addons, &scene_node_update_observer_impl, &scene_node_update_observer_impl);
  }
  wl_signal_add(&observer->update, listener);
  return true;
}

static void blur_sources_note(struct wlr_scene* scene, struct wlr_scene_node* changed);
static void blur_sources_note_damage(struct wlr_scene* scene, struct wlr_scene_node* leaf, const pixman_region32_t* damage);

static void scene_node_notify_observers(struct wlr_scene_node* node) {
  struct wlr_scene_node* changed = node;
  scene_node_get_root(node)->update_serial++;
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_node_update_observer* observer = scene_node_update_observer_get(node);
    if (observer != NULL) {
      wl_signal_emit_mutable(&observer->update, changed);
    }
  }
}

static void scene_node_note_update(struct wlr_scene_node* node) {
  scene_node_get_root(node)->hit_serial++;
  scene_node_notify_observers(node);
  blur_sources_note(scene_node_get_root(node), node);
}

// New content inside a leaf whose layout box did not change: `damage` (layout coordinates) is all a blur samples anew.
static void scene_node_note_damage(struct wlr_scene_node* node, const pixman_region32_t* damage) {
  scene_node_notify_observers(node);
  blur_sources_note_damage(scene_node_get_root(node), node, damage);
}

// One tree an optimized blur samples.
struct optimized_blur_source {
  struct wl_list link; // wlr_scene.blur_sources
  struct wlr_scene_optimized_blur* blur;
  struct wlr_scene_node* node;
  struct wl_listener source_destroy;
  struct wl_listener blur_destroy;
};

// The layout area a leaf under a source tree could show pixels in at its last update, so a move or hide re-renders it.
struct blur_source_leaf {
  struct wlr_addon addon;
  struct wlr_scene_node* node;
  pixman_region32_t area;
};

static bool node_is_under(struct wlr_scene_node* node, struct wlr_scene_node* source) {
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    if (node == source) {
      return true;
    }
  }
  return false;
}

static bool blur_sources_contain(struct wlr_scene* scene, struct wlr_scene_node* node) {
  struct optimized_blur_source* source;
  wl_list_for_each(source, &scene->blur_sources, link) {
    if (node_is_under(node, source->node)) {
      return true;
    }
  }
  return false;
}

static void optimized_blur_mark_dirty_area(struct wlr_scene_optimized_blur* blur_node, const pixman_region32_t* area);

static void blur_sources_mark(struct wlr_scene* scene, struct wlr_scene_node* leaf, const pixman_region32_t* area) {
  struct optimized_blur_source* source;
  wl_list_for_each(source, &scene->blur_sources, link) {
    if (node_is_under(leaf, source->node)) {
      optimized_blur_mark_dirty_area(source->blur, area);
    }
  }
}

// Where a leaf at x, y with these effect bounds can show pixels: nothing outside the content its client declared.
static void
blur_source_area(struct wlr_scene_node* leaf, int x, int y, const struct wlr_box* bounds, pixman_region32_t* area) {
  pixman_region32_union_rect(area, area, bounds->x, bounds->y, bounds->width, bounds->height);
  if (leaf->type == WLR_SCENE_NODE_BUFFER && wlr_scene_buffer_from_node(leaf)->has_content_region) {
    struct wlr_box size = {0};
    scene_node_get_size(leaf, &size.width, &size.height);
    // An effect can draw outside the surface.
    if (wlr_box_equal(&size, bounds)) {
      pixman_region32_intersect(area, area, &wlr_scene_buffer_from_node(leaf)->content_region);
    }
  }
  pixman_region32_translate(area, x, y);
}

static void blur_source_leaf_free(struct blur_source_leaf* leaf) {
  wlr_addon_finish(&leaf->addon);
  pixman_region32_fini(&leaf->area);
  free(leaf);
}

static void blur_source_leaf_destroy(struct wlr_addon* addon) {
  struct blur_source_leaf* leaf = wl_container_of(addon, leaf, addon);
  // A destroyed leaf leaves its last area; a source tree that is itself going away has already unregistered.
  blur_sources_mark(scene_node_get_root(leaf->node), leaf->node, &leaf->area);
  blur_source_leaf_free(leaf);
}

static const struct wlr_addon_interface blur_source_leaf_impl = {
    .name = "wlr_scene_blur_source_leaf",
    .destroy = blur_source_leaf_destroy,
};

static void blur_sources_note_leaves(struct wlr_scene* scene, struct wlr_scene_node* node) {
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) { blur_sources_note_leaves(scene, child); }
    return;
  }
  struct wlr_addon* addon = wlr_addon_find(&node->addons, scene, &blur_source_leaf_impl);
  struct blur_source_leaf* leaf = addon != NULL ? wl_container_of(addon, leaf, addon) : NULL;
  if (leaf != NULL) {
    blur_sources_mark(scene, node, &leaf->area);
  }
  int x, y;
  struct wlr_box box;
  if (!wlr_scene_node_coords(node, &x, &y) || !wlr_scene_node_effect_bounds(node, &box)) {
    if (leaf != NULL) {
      blur_source_leaf_free(leaf);
    }
    return;
  }
  if (leaf == NULL) {
    leaf = calloc(1, sizeof(*leaf));
    if (leaf == NULL) {
      wlr_log(WLR_ERROR, "failed to allocate a blur source leaf");
      pixman_region32_t area;
      pixman_region32_init(&area);
      blur_source_area(node, x, y, &box, &area);
      blur_sources_mark(scene, node, &area);
      pixman_region32_fini(&area);
      return;
    }
    leaf->node = node;
    pixman_region32_init(&leaf->area);
    wlr_addon_init(&leaf->addon, &node->addons, scene, &blur_source_leaf_impl);
  }
  pixman_region32_clear(&leaf->area);
  blur_source_area(node, x, y, &box, &leaf->area);
  blur_sources_mark(scene, node, &leaf->area);
}

static void blur_sources_note(struct wlr_scene* scene, struct wlr_scene_node* changed) {
  if (wl_list_empty(&scene->blur_sources) || !blur_sources_contain(scene, changed)) {
    return;
  }
  blur_sources_note_leaves(scene, changed);
}

static void blur_sources_note_damage(struct wlr_scene* scene, struct wlr_scene_node* leaf, const pixman_region32_t* damage) {
  if (wl_list_empty(&scene->blur_sources) || !blur_sources_contain(scene, leaf)) {
    return;
  }
  // A leaf not seen yet has no area on record: note it whole once.
  if (wlr_addon_find(&leaf->addons, scene, &blur_source_leaf_impl) == NULL) {
    blur_sources_note_leaves(scene, leaf);
    return;
  }
  blur_sources_mark(scene, leaf, damage);
}

static void optimized_blur_source_destroy(struct optimized_blur_source* source) {
  wl_list_remove(&source->link);
  wl_list_remove(&source->source_destroy.link);
  wl_list_remove(&source->blur_destroy.link);
  free(source);
}

static void optimized_blur_source_handle_source_destroy(struct wl_listener* listener, void* data) {
  struct optimized_blur_source* source = wl_container_of(listener, source, source_destroy);
  optimized_blur_source_destroy(source);
}

static void optimized_blur_source_handle_blur_destroy(struct wl_listener* listener, void* data) {
  struct optimized_blur_source* source = wl_container_of(listener, source, blur_destroy);
  optimized_blur_source_destroy(source);
}

void wlr_scene_optimized_blur_add_source(struct wlr_scene_optimized_blur* blur_node, struct wlr_scene_node* node) {
  struct optimized_blur_source* source = calloc(1, sizeof(*source));
  if (source == NULL) {
    wlr_log(WLR_ERROR, "failed to allocate an optimized blur source");
    return;
  }
  source->blur = blur_node;
  source->node = node;
  source->source_destroy.notify = optimized_blur_source_handle_source_destroy;
  wl_signal_add(&node->events.destroy, &source->source_destroy);
  source->blur_destroy.notify = optimized_blur_source_handle_blur_destroy;
  wl_signal_add(&blur_node->node.events.destroy, &source->blur_destroy);
  wl_list_insert(&scene_node_get_root(node)->blur_sources, &source->link);
  // Leaves drawn before the registration get their box now; the cache re-renders whole at its next frame.
  blur_sources_note_leaves(scene_node_get_root(node), node);
  wlr_scene_optimized_blur_mark_dirty(blur_node);
}

struct highlight_region {
  pixman_region32_t region;
  struct timespec when;
  struct wl_list link;
};

// Addons preserve the wlroots node/tree ABI. Each scene keeps its own list so
// one scene's effects never change another scene's policy (a view's capture
// scene must not inherit the desktop's animation state).
struct scene_animation {
  struct wlr_addon addon;
  struct wl_list link; // scene_effects.animations
  struct wlr_scene_node* node;
  struct wlr_scene* scene;
  struct fx_effect_shader* shaders[FX_ANIMATION_SLOTS];
  struct fx_animation_parameters parameters[FX_ANIMATION_SLOTS];
  struct fx_animation_history histories[FX_ANIMATION_SLOTS];
  // Opaque identity shared by roots whose native backdrop belongs together.
  const void* isolation_group;
  unsigned isolation_slot;
  bool output_clip_enabled;
  struct wlr_box output_clip;
  // Populated-slot classes. Transient slots keep the scene-wide conservative
  // policy; persistent slots only ever affect their own subtree and outputs.
  // Bounded slots are transient slots whose programs are all shape-preserving
  // and pointwise: their result stays inside the node's bounds, so they only
  // damage, uncull, and veto scanout for their own subtree and outputs.
  bool transient;
  bool persistent;
  bool bounded;
  bool in_place;
  struct scene_light* light;
};

struct scene_effects {
  struct wlr_addon addon;
  struct wlr_scene* scene;
  struct wl_list animations; // scene_animation.link
  unsigned transient;
  unsigned persistent;
  unsigned bounded;
  struct wlr_scene_tree* light_layer;
  struct wl_listener light_layer_destroy;
};

static void output_effects_release_capture(struct wlr_scene_output* scene_output);

static void scene_effects_destroy(struct wlr_addon* addon) {
  struct scene_effects* effects = wl_container_of(addon, effects, addon);
  // Frames of a scene without effect state neither save nor release captures.
  struct wlr_scene_output* output;
  wl_list_for_each(output, &effects->scene->outputs, link) { output_effects_release_capture(output); }
  // Scene teardown finishes the root's addons before destroying descendants
  // that still carry slots; they leave an empty list of their own.
  struct scene_animation *animation, *tmp;
  wl_list_for_each_safe(animation, tmp, &effects->animations, link) {
    wl_list_remove(&animation->link);
    wl_list_init(&animation->link);
  }
  if (effects->light_layer != NULL) {
    wl_list_remove(&effects->light_layer_destroy.link);
  }
  wlr_addon_finish(addon);
  free(effects);
}

static const struct wlr_addon_interface scene_effects_impl = {
    .name = "scene_effects",
    .destroy = scene_effects_destroy,
};

static struct scene_effects* scene_effects_get(struct wlr_scene* scene, bool create) {
  struct wlr_addon* addon = wlr_addon_find(&scene->tree.node.addons, &scene_effects_impl, &scene_effects_impl);
  if (addon != NULL) {
    struct scene_effects* effects = wl_container_of(addon, effects, addon);
    return effects;
  }
  if (!create) {
    return NULL;
  }
  struct scene_effects* effects = calloc(1, sizeof(*effects));
  if (effects == NULL) {
    return NULL;
  }
  effects->scene = scene;
  wl_list_init(&effects->animations);
  wlr_addon_init(&effects->addon, &scene->tree.node.addons, &scene_effects_impl, &scene_effects_impl);
  return effects;
}

static bool slot_bounded(unsigned slot, const struct fx_effect_shader* shader) {
  return !fx_slot_persistent(slot) && !fx_slot_expands(slot) && shader != NULL && shader->shape_preserving;
}

static void scene_animation_classify(struct scene_animation* animation) {
  animation->transient = false;
  animation->persistent = false;
  animation->in_place = false;
  bool bounded = false;
  for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
    if (animation->shaders[slot] == NULL) {
      continue;
    }
    if (fx_slot_persistent(slot)) {
      animation->persistent = true;
    } else if (slot_bounded(slot, animation->shaders[slot])) {
      bounded = true;
    } else {
      animation->transient = true;
    }
    animation->in_place |= fx_slot_in_place(slot);
  }
  animation->bounded = bounded && !animation->transient;
}

static void scene_effects_recount(struct scene_effects* effects) {
  effects->transient = 0;
  effects->persistent = 0;
  effects->bounded = 0;
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    effects->transient += animation->transient;
    effects->persistent += animation->persistent;
    effects->bounded += animation->bounded;
  }
}

static int animation_expand(const struct scene_animation* animation) {
  int expand = 0;
  for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
    if (animation->shaders[slot] != NULL && fx_slot_expands(slot) && animation->parameters[slot].expand > expand) {
      expand = animation->parameters[slot].expand;
    }
  }
  return expand;
}

struct animation_shadow {
  struct wlr_addon addon;
  struct wl_listener source_destroy;
  struct wlr_scene_shadow* shadow;
  struct wlr_scene_node* source;
  float color[4];
};

static void animation_shadow_destroy(struct wlr_addon* addon) {
  struct animation_shadow* shadow = wl_container_of(addon, shadow, addon);
  if (shadow->source != NULL) {
    wl_list_remove(&shadow->source_destroy.link);
  }
  wlr_addon_finish(addon);
  free(shadow);
}

static const struct wlr_addon_interface animation_shadow_impl = {
    .name = "animation_shadow",
    .destroy = animation_shadow_destroy,
};

static struct animation_shadow* animation_shadow_get(struct wlr_scene_node* node) {
  struct wlr_addon* addon = wlr_addon_find(&node->addons, &animation_shadow_impl, &animation_shadow_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct animation_shadow* shadow = wl_container_of(addon, shadow, addon);
  return shadow;
}

static void animation_shadow_source_destroy(struct wl_listener* listener, void* data) {
  struct animation_shadow* shadow = wl_container_of(listener, shadow, source_destroy);
  wl_list_remove(&shadow->source_destroy.link);
  shadow->source = NULL;
  wlr_scene_node_set_enabled(&shadow->shadow->node, false);
}

void wlr_scene_shadow_set_animation_source(
    struct wlr_scene_shadow* node, struct wlr_scene_node* source, const float color[4]
) {
  struct animation_shadow* shadow = animation_shadow_get(&node->node);
  if (shadow != NULL && shadow->source == source && source != NULL) {
    memcpy(shadow->color, color, sizeof(shadow->color));
    return;
  }
  if (shadow != NULL) {
    animation_shadow_destroy(&shadow->addon);
  }
  if (source == NULL) {
    return;
  }
  shadow = calloc(1, sizeof(*shadow));
  if (shadow == NULL) {
    return;
  }
  shadow->source = source;
  shadow->shadow = node;
  memcpy(shadow->color, color, sizeof(shadow->color));
  shadow->source_destroy.notify = animation_shadow_source_destroy;
  wl_signal_add(&source->events.destroy, &shadow->source_destroy);
  wlr_addon_init(&shadow->addon, &node->node.addons, &animation_shadow_impl, &animation_shadow_impl);
}

// A border slot's light: an input-transparent rect in the scene's light layer
// that marks where the light draws and what it damages.
struct scene_light {
  struct wlr_addon addon;
  struct wlr_scene_rect* rect;
  struct scene_animation* source;
  struct fx_effect_light_cache* cache;
};

static void scene_light_destroy(struct wlr_addon* addon) {
  struct scene_light* light = wl_container_of(addon, light, addon);
  if (light->source != NULL) {
    light->source->light = NULL;
  }
  fx_effect_light_cache_destroy(light->cache);
  wlr_addon_finish(addon);
  free(light);
}

static const struct wlr_addon_interface scene_light_impl = {
    .name = "scene_effect_light",
    .destroy = scene_light_destroy,
};

static struct scene_light* scene_light_from_node(struct wlr_scene_node* node) {
  struct wlr_addon* addon = wlr_addon_find(&node->addons, &scene_light_impl, &scene_light_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct scene_light* light = wl_container_of(addon, light, addon);
  return light;
}

static void scene_light_remove(struct scene_animation* animation) {
  if (animation->light != NULL) {
    struct wlr_scene_rect* rect = animation->light->rect;
    animation->light->source = NULL;
    animation->light = NULL;
    wlr_scene_node_destroy(&rect->node); // destroys the addon with it
  }
}

static void scene_animation_destroy(struct wlr_addon* addon) {
  struct scene_animation* animation = wl_container_of(addon, animation, addon);
  scene_light_remove(animation);
  for (unsigned i = 0; i < FX_ANIMATION_SLOTS; i++) {
    fx_effect_shader_unref(animation->shaders[i]);
    fx_animation_history_finish(&animation->histories[i]);
  }
  wl_list_remove(&animation->link);
  struct scene_effects* effects = scene_effects_get(animation->scene, false);
  if (effects != NULL) {
    scene_effects_recount(effects);
    if (wl_list_empty(&effects->animations) && effects->light_layer == NULL) {
      scene_effects_destroy(&effects->addon);
    }
  }
  wlr_addon_finish(addon);
  free(animation);
}

static const struct wlr_addon_interface scene_animation_impl = {
    .name = "scene_animation",
    .destroy = scene_animation_destroy,
};

static struct scene_animation* scene_animation_get(struct wlr_scene_node* node) {
  struct wlr_addon* addon = wlr_addon_find(&node->addons, &scene_animation_impl, &scene_animation_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct scene_animation* animation = wl_container_of(addon, animation, addon);
  return animation;
}

// The nearest self-or-ancestor carrying any populated slot. Callers guard
// with the scene counts so the walk never runs on an effect-free scene.
static struct scene_animation* effect_over_node(struct wlr_scene_node* node) {
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_animation* animation = scene_animation_get(node);
    if (animation != NULL) {
      return animation;
    }
  }
  return NULL;
}

static void scene_buffer_set_buffer(struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer);
static void scene_buffer_set_texture(struct wlr_scene_buffer* scene_buffer, struct wlr_texture* texture);
static void scene_effect_damage_margins(struct wlr_scene_node* node);

static void scene_output_drop_corner_tiles(struct wlr_scene_output* scene_output);

void wlr_scene_node_destroy(struct wlr_scene_node* node) {
  if (node == NULL) {
    return;
  }

  // We want to call the destroy listeners before we do anything else
  // in case the destroy signal would like to remove children before they
  // are recursively destroyed.
  wl_signal_emit_mutable(&node->events.destroy, NULL);
  // Effect margins are damaged while the slots still exist: finishing the
  // addons drops them before the disable damage below.
  scene_effect_damage_margins(node);
  wlr_addon_set_finish(&node->addons);

  wlr_scene_node_set_enabled(node, false);

  struct wlr_scene* scene = scene_node_get_root(node);
  if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);

    uint64_t active = scene_buffer->active_outputs;
    if (active) {
      struct wlr_scene_output* scene_output;
      wl_list_for_each(scene_output, &scene->outputs, link) {
        if (active & (1ull << scene_output->index)) {
          wl_signal_emit_mutable(&scene_buffer->events.output_leave, scene_output);
        }
      }
    }

    // The late latch reads the last frame's scanout buffer at the next frame's start, before a build replaces it.
    struct wlr_scene_output* scanout_output;
    wl_list_for_each(scanout_output, &scene->outputs, link) {
      if (scanout_output->direct_scanout_buffer == scene_buffer) {
        scanout_output->direct_scanout_buffer = NULL;
      }
      if (scanout_output->corners.window == scene_buffer) {
        scene_output_drop_corner_tiles(scanout_output);
        scanout_output->corners.window = NULL;
      }
    }

    scene_buffer_set_buffer(scene_buffer, NULL);
    scene_buffer_set_texture(scene_buffer, NULL);
    pixman_region32_fini(&scene_buffer->opaque_region);
    pixman_region32_fini(&scene_buffer->content_region);
    wlr_drm_syncobj_timeline_unref(scene_buffer->wait_timeline);
    linked_node_destroy(&scene_buffer->blur);

    assert(wl_list_empty(&scene_buffer->events.output_leave.listener_list));
    assert(wl_list_empty(&scene_buffer->events.output_enter.listener_list));
    assert(wl_list_empty(&scene_buffer->events.outputs_update.listener_list));
    assert(wl_list_empty(&scene_buffer->events.output_sample.listener_list));
    assert(wl_list_empty(&scene_buffer->events.frame_done.listener_list));
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);

    if (scene_tree == &scene->tree) {
      assert(!node->parent);
      struct wlr_scene_output *scene_output, *scene_output_tmp;
      wl_list_for_each_safe(scene_output, scene_output_tmp, &scene->outputs, link) {
        wlr_scene_output_destroy(scene_output);
      }

      wl_list_remove(&scene->linux_dmabuf_v1_destroy.link);
      wl_list_remove(&scene->gamma_control_manager_v1_destroy.link);
      wl_list_remove(&scene->gamma_control_manager_v1_set_gamma.link);
      wl_list_remove(&scene->color_manager_v1_destroy.link);
      pixman_region32_fini(&scene->blur_visibility_stale);
      pixman_region32_fini(&scene->batch_update);
      pixman_region32_fini(&scene->batch_damage);
      pixman_region32_fini(&scene->batch_backdrop_damage);
    } else {
      assert(node->parent);
    }

    struct wlr_scene_node *child, *child_tmp;
    wl_list_for_each_safe(child, child_tmp, &scene_tree->children, link) { wlr_scene_node_destroy(child); }
  } else if (node->type == WLR_SCENE_NODE_BLUR) {
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    linked_node_destroy(&blur->transparency_mask_source);
    linked_node_destroy(&blur->front_source);
    fx_backdrop_probe_destroy(blur->backdrop_probe);
    pixman_region32_fini(&blur->uncovered);
  } else if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
    struct wlr_scene_optimized_blur* optimized = wlr_scene_optimized_blur_from_node(node);
    pixman_region32_fini(&optimized->pending);
    pixman_region32_fini(&optimized->consumers);
    pixman_region32_fini(&optimized->ahead);
  }

  assert(wl_list_empty(&node->events.destroy.listener_list));

  wl_list_remove(&node->link);
  pixman_region32_fini(&node->visible);
  free(node);
}

static void scene_tree_init(struct wlr_scene_tree* tree, struct wlr_scene_tree* parent) {
  *tree = (struct wlr_scene_tree){0};
  scene_node_init(&tree->node, WLR_SCENE_NODE_TREE, parent);
  wl_list_init(&tree->children);
}

uint64_t wlr_scene_hit_serial(const struct wlr_scene* scene) { return scene->hit_serial; }

uint64_t wlr_scene_output_layout_serial(const struct wlr_scene_output* scene_output) {
  return scene_output->layout_serial;
}

struct wlr_scene* wlr_scene_create(void) {
  struct wlr_scene* scene = calloc(1, sizeof(*scene));
  if (scene == NULL) {
    return NULL;
  }

  scene_tree_init(&scene->tree, NULL);

  wl_list_init(&scene->outputs);
  wl_list_init(&scene->blur_sources);
  wl_signal_init(&scene->events.buffer_visibility);
  wl_signal_init(&scene->events.input_region);
  wl_list_init(&scene->linux_dmabuf_v1_destroy.link);
  wl_list_init(&scene->gamma_control_manager_v1_destroy.link);
  wl_list_init(&scene->gamma_control_manager_v1_set_gamma.link);
  wl_list_init(&scene->color_manager_v1_destroy.link);

  scene->restack_xwayland_surfaces = true;

  const char* debug_damage_options[] = {"none", "rerender", "highlight", NULL};

  scene->debug_damage_option = env_parse_switch("WLR_SCENE_DEBUG_DAMAGE", debug_damage_options);
  scene->direct_scanout = !env_parse_bool("WLR_SCENE_DISABLE_DIRECT_SCANOUT");
  scene->calculate_visibility = !env_parse_bool("WLR_SCENE_DISABLE_VISIBILITY");
  scene->highlight_transparent_region = env_parse_bool("WLR_SCENE_HIGHLIGHT_TRANSPARENT_REGION");

  scene->blur_data = blur_data_get_default();
  scene->background_color[3] = 1.0f;
  pixman_region32_init(&scene->blur_visibility_stale);
  pixman_region32_init(&scene->batch_update);
  pixman_region32_init(&scene->batch_damage);
  pixman_region32_init(&scene->batch_backdrop_damage);

  return scene;
}

struct wlr_scene_tree* wlr_scene_tree_create(struct wlr_scene_tree* parent) {
  assert(parent);

  struct wlr_scene_tree* tree = calloc(1, sizeof(*tree));
  if (tree == NULL) {
    return NULL;
  }

  scene_tree_init(tree, parent);
  return tree;
}

_Static_assert(
    offsetof(struct wlr_scene_node, x) == offsetof(struct wlr_scene_node, enabled) + sizeof(int),
    "the clip flags outgrew the padding after enabled"
);

// Per-tree clip, kept out of line: struct wlr_scene embeds wlr_scene_tree by
// value, so growing that struct would move every wlr_scene member that follows
// it out from under the scene helpers a compositor links from wlroots proper.
struct scene_tree_clip {
  struct wlr_addon addon;
  struct wlr_box box;
};

static void scene_tree_clip_addon_destroy(struct wlr_addon* addon) {
  struct scene_tree_clip* clip = wl_container_of(addon, clip, addon);
  wlr_addon_finish(&clip->addon);
  free(clip);
}

static const struct wlr_addon_interface scene_tree_clip_addon_impl = {
    .name = "scene_tree_clip",
    .destroy = scene_tree_clip_addon_destroy,
};

// NULL when the tree is unclipped. The impl doubles as the addon owner: there is
// exactly one clip per tree.
static struct scene_tree_clip* scene_tree_clip_try_get(struct wlr_scene_tree* tree) {
  if (!tree->node.tree_clipped) {
    return NULL;
  }
  struct wlr_addon* addon =
      wlr_addon_find(&tree->node.addons, &scene_tree_clip_addon_impl, &scene_tree_clip_addon_impl);
  if (addon == NULL) {
    return NULL;
  }

  struct scene_tree_clip* clip = wl_container_of(addon, clip, addon);
  return clip;
}

// An arbitrary clip is independent of a tree's rectangular clip, so callers can
// apply a shape without replacing the output or workspace containment scissor.
struct scene_node_clip {
  struct wlr_addon addon;
  pixman_region32_t region;
};

static void scene_node_clip_addon_destroy(struct wlr_addon* addon) {
  struct scene_node_clip* clip = wl_container_of(addon, clip, addon);
  wlr_addon_finish(&clip->addon);
  pixman_region32_fini(&clip->region);
  free(clip);
}

static const struct wlr_addon_interface scene_node_clip_addon_impl = {
    .name = "scene_node_clip",
    .destroy = scene_node_clip_addon_destroy,
};

static struct scene_node_clip* scene_node_clip_try_get(const struct wlr_scene_node* node) {
  if (!node->region_clipped) {
    return NULL;
  }
  struct wlr_addon* addon =
      wlr_addon_find((struct wlr_addon_set*)&node->addons, &scene_node_clip_addon_impl, &scene_node_clip_addon_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct scene_node_clip* clip = wl_container_of(addon, clip, addon);
  return clip;
}

// Copies this node's combined clip in layout coordinates. Unlike an empty
// rectangle passed to the rectangular API, an empty region clips everything.
static bool scene_node_local_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* region) {
  struct scene_node_clip* clip = scene_node_clip_try_get(node);
  struct scene_tree_clip* rectangle =
      node->type == WLR_SCENE_NODE_TREE ? scene_tree_clip_try_get(wlr_scene_tree_from_node(node)) : NULL;
  if (clip == NULL && rectangle == NULL) {
    return false;
  }
  if (clip != NULL) {
    pixman_region32_copy(region, &clip->region);
    if (rectangle != NULL) {
      pixman_region32_intersect_rect(
          region, region, rectangle->box.x, rectangle->box.y, rectangle->box.width, rectangle->box.height
      );
    }
  } else {
    pixman_region32_union_rect(
        region, region, rectangle->box.x, rectangle->box.y, rectangle->box.width, rectangle->box.height
    );
  }
  pixman_region32_translate(region, lx, ly);
  return true;
}

typedef bool (*scene_node_box_iterator_func_t)(
    struct wlr_scene_node* node, int sx, int sy, const pixman_region32_t* acc_clip, void* data
);

// acc_clip intersects every clip above and on node, in layout coordinates.
// NULL means unrestricted, while an empty region means fully clipped. Do not
// narrow the search box: nodes leaving a clip must still have visibility reset.
static bool _scene_nodes_in_box(
    struct wlr_scene_node* node, struct wlr_box* box, scene_node_box_iterator_func_t iterator, void* user_data, int lx,
    int ly, const pixman_region32_t* acc_clip
) {
  if (!node->enabled) {
    return false;
  }

  pixman_region32_t local_clip;
  pixman_region32_init(&local_clip);
  const bool has_clip = scene_node_local_clip(node, lx, ly, &local_clip);
  if (has_clip) {
    if (acc_clip != NULL) {
      pixman_region32_intersect(&local_clip, &local_clip, acc_clip);
    }
    acc_clip = &local_clip;
  }

  bool found = false;
  switch (node->type) {
  case WLR_SCENE_NODE_TREE:;
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each_reverse(child, &scene_tree->children, link) {
      if (_scene_nodes_in_box(child, box, iterator, user_data, lx + child->x, ly + child->y, acc_clip)) {
        found = true;
        break;
      }
    }
    break;
  case WLR_SCENE_NODE_RECT:
  case WLR_SCENE_NODE_BORDER:
  case WLR_SCENE_NODE_BUFFER:
  case WLR_SCENE_NODE_SHADOW:
  case WLR_SCENE_NODE_OPTIMIZED_BLUR:
  case WLR_SCENE_NODE_BLUR:;
    struct wlr_box node_box = {.x = lx, .y = ly};
    scene_node_get_size(node, &node_box.width, &node_box.height);
    found = wlr_box_intersection(&node_box, &node_box, box) && iterator(node, lx, ly, acc_clip, user_data);
    break;
  }

  pixman_region32_fini(&local_clip);
  return found;
}

// Seeds walks started below the scene root with every ancestor's clip.
static bool scene_node_ancestor_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* acc) {
  struct wlr_scene_tree* parent = node->parent;
  if (parent == NULL) {
    return false;
  }

  int plx = lx - node->x;
  int ply = ly - node->y;
  bool clipped = scene_node_ancestor_clip(&parent->node, plx, ply, acc);
  pixman_region32_t parent_clip;
  pixman_region32_init(&parent_clip);
  if (scene_node_local_clip(&parent->node, plx, ply, &parent_clip)) {
    if (clipped) {
      pixman_region32_intersect(acc, acc, &parent_clip);
    } else {
      pixman_region32_copy(acc, &parent_clip);
    }
    clipped = true;
  }
  pixman_region32_fini(&parent_clip);
  return clipped;
}

static bool scene_nodes_in_box(
    struct wlr_scene_node* node, struct wlr_box* box, scene_node_box_iterator_func_t iterator, void* user_data
) {
  int x, y;
  wlr_scene_node_coords(node, &x, &y);

  pixman_region32_t acc_clip;
  pixman_region32_init(&acc_clip);
  bool clipped = scene_node_ancestor_clip(node, x, y, &acc_clip);
  bool found = _scene_nodes_in_box(node, box, iterator, user_data, x, y, clipped ? &acc_clip : NULL);
  pixman_region32_fini(&acc_clip);
  return found;
}

// How far from the corner of its box a smooth corner still curves (corner_alpha.frag), with its antialiased pixel.
static int corner_extent(int radius, int width, int height) {
  const float curve = (float)radius * (1.0f + 0.88f * (float)TOKEN_RADIUS_SMOOTHING);
  return radius > 0 ? (int)ceilf(fminf(curve, (float)(width < height ? width : height) * 0.5f)) + 1 : 0;
}

// A negative radius (concave flare) leaves no corner arc inside the box.
static pixman_region32_t
create_corner_location_region(struct fx_corner_radii corners, int x, int y, int width, int height) {
  corners.top_left = corner_extent(corners.top_left, width, height);
  corners.top_right = corner_extent(corners.top_right, width, height);
  corners.bottom_left = corner_extent(corners.bottom_left, width, height);
  corners.bottom_right = corner_extent(corners.bottom_right, width, height);
  pixman_region32_t corner_region;
  pixman_region32_init(&corner_region);
  if (corners.top_left > 0) {
    pixman_region32_union_rect(&corner_region, &corner_region, x, y, corners.top_left, corners.top_left);
  }

  if (corners.top_right > 0) {
    pixman_region32_union_rect(
        &corner_region, &corner_region, x + (width - corners.top_right), y, corners.top_right, corners.top_right
    );
  }

  if (corners.bottom_left > 0) {
    pixman_region32_union_rect(
        &corner_region, &corner_region, x, y + (height - corners.bottom_left), corners.bottom_left, corners.bottom_left
    );
  }

  if (corners.bottom_right > 0) {
    pixman_region32_union_rect(
        &corner_region, &corner_region, x + (width - corners.bottom_right), y + (height - corners.bottom_right),
        corners.bottom_right, corners.bottom_right
    );
  }

  return corner_region;
}

// The blur draws opaque in fx_render_pass_add_blur (fade_from_source) whenever the optimized cache is usable.
static bool blur_draws_opaque(struct wlr_scene_blur* blur) {
  return blur->fade_from_source && blur->should_only_blur_bottom_layer && blur->strength == 1.0f && blur->lens == 0.0f
      && !blur->glass.on && wlr_scene_blur_get_transparency_mask_source(blur) == NULL;
}

// Nodes marked in any scene: at 0 no query walks the ancestors.
static int capture_excluded_count;

static void capture_excluded_destroy(struct wlr_addon* addon) {
  capture_excluded_count--;
  wlr_addon_finish(addon);
  free(addon);
}

static const struct wlr_addon_interface capture_excluded_impl = {
    .name = "capture_excluded",
    .destroy = capture_excluded_destroy,
};

static struct wlr_addon* capture_excluded_mark(struct wlr_scene_node* node) {
  return wlr_addon_find(&node->addons, &capture_excluded_impl, &capture_excluded_impl);
}

bool wlr_scene_any_capture_excluded(void) { return capture_excluded_count > 0; }

bool wlr_scene_node_capture_excluded(struct wlr_scene_node* node) {
  if (capture_excluded_count == 0) {
    return false;
  }
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    if (capture_excluded_mark(node) != NULL) {
      return true;
    }
  }
  return false;
}

// `effects` is the scene's effect state, already looked up by the caller (NULL
// when the scene has none). Transient animations keep the conservative
// scene-wide policy. A persistent effect only exempts its own subtree: the
// program may expose pixels its input would have covered.
static void scene_node_opaque_region(
    const struct scene_effects* effects, struct wlr_scene_node* node, int x, int y, pixman_region32_t* opaque
) {
  if (effects != NULL
      && (effects->transient > 0
          || ((effects->persistent > 0 || effects->bounded > 0) && effect_over_node(node) != NULL))) {
    return;
  }
  // A capture leaves the node out, so what lies under it must stay drawn.
  if (wlr_scene_node_capture_excluded(node)) {
    return;
  }
  int width, height;
  scene_node_get_size(node, &width, &height);

  if (node->type == WLR_SCENE_NODE_RECT) {
    struct wlr_scene_rect* scene_rect = wlr_scene_rect_from_node(node);
    if (scene_rect->color[3] != 1) {
      return;
    }

    pixman_region32_fini(opaque);
    pixman_region32_init_rect(opaque, x, y, width, height);

    // subtract corners from opaque region
    if (!fx_corner_radii_is_empty(&scene_rect->corners)) {
      pixman_region32_t corners = create_corner_location_region(scene_rect->corners, x, y, width, height);
      pixman_region32_subtract(opaque, opaque, &corners);
      pixman_region32_fini(&corners);
    }

    // subtract clipped area from opaque region
    if (!wlr_box_empty(&scene_rect->clipped_region.area)) {
      struct wlr_box* clipped = &scene_rect->clipped_region.area;
      pixman_region32_t clipped_region;
      pixman_region32_init_rect(&clipped_region, clipped->x + x, clipped->y + y, clipped->width, clipped->height);
      pixman_region32_subtract(opaque, opaque, &clipped_region);
      pixman_region32_fini(&clipped_region);
    }
    return;
  } else if (node->type == WLR_SCENE_NODE_BORDER) {
    // Border edges are antialiased and the center is transparent.
    return;
  } else if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);

    if (!scene_buffer->buffer) {
      return;
    }

    if (scene_buffer->opacity != 1 || !wlr_fbox_empty(&scene_buffer->exact_box)) {
      return;
    }

    // Tilted edges and rounded corners leave what lies under the bounds visible: only the upright box inside them is
    // opaque.
    if (scene_buffer->has_perspective) {
      const struct wlr_scene_buffer_perspective* p = &scene_buffer->perspective;
      const float radius =
          fmaxf(fmaxf(p->corner_radii[0], p->corner_radii[1]), fmaxf(p->corner_radii[2], p->corner_radii[3]));
      struct wlr_box solid;
      if (scene_buffer->buffer_is_opaque
          && fx_perspective_solid_box(p->homography, p->card_width, p->card_height, radius, &solid)) {
        pixman_region32_fini(opaque);
        pixman_region32_init_rect(opaque, solid.x, solid.y, solid.width, solid.height);
        pixman_region32_intersect_rect(opaque, opaque, 0, 0, width, height);
        pixman_region32_translate(opaque, x, y);
      }
      return;
    }

    if (!scene_buffer->buffer_is_opaque && !scene_buffer->over_black) {
      pixman_region32_copy(opaque, &scene_buffer->opaque_region);
      pixman_region32_intersect_rect(opaque, opaque, 0, 0, width, height);
      pixman_region32_translate(opaque, x, y);
    } else {
      pixman_region32_fini(opaque);
      pixman_region32_init_rect(opaque, x, y, width, height);
    }

    // The draw is confined to the corner box and rounded at its corners, so
    // neither the part outside it nor the area under an arc is opaque.
    struct wlr_box arc_box = {x, y, width, height};
    if (!wlr_box_empty(&scene_buffer->corner_box)) {
      arc_box = scene_buffer->corner_box;
      arc_box.x += x;
      arc_box.y += y;
      pixman_region32_intersect_rect(opaque, opaque, arc_box.x, arc_box.y, arc_box.width, arc_box.height);
    }

    if (!fx_corner_radii_is_empty(&scene_buffer->corners)) {
      pixman_region32_t corners =
          create_corner_location_region(scene_buffer->corners, arc_box.x, arc_box.y, arc_box.width, arc_box.height);
      pixman_region32_subtract(opaque, opaque, &corners);
      pixman_region32_fini(&corners);
    }

    return;
  } else if (node->type == WLR_SCENE_NODE_SHADOW) {
    // TODO: test & handle case of blur sigma = 0 and color[3] = 1?
    return;
  } else if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR || node->type == WLR_SCENE_NODE_BLUR) {
    // Always transparent
    return;
  }

  pixman_region32_fini(opaque);
  pixman_region32_init_rect(opaque, x, y, width, height);
}

// Opaque area of a subtree in its parent's coordinates. Ignores effects on common ancestors, which transform the
// caller's sibling alike.
static void scene_subtree_opaque_region(struct wlr_scene_node* node, int x, int y, pixman_region32_t* out) {
  // A node's own effect (a window shader) may change alpha or shape: only a common ancestor's is ignored.
  if (!node->enabled || scene_animation_get(node) != NULL) {
    return;
  }
  x += node->x;
  y += node->y;
  pixman_region32_t region;
  pixman_region32_init(&region);
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
      scene_subtree_opaque_region(child, x, y, &region);
    }
  } else {
    // over_black counts a buffer as opaque because a backdrop is under it: here that backdrop is the question.
    struct wlr_scene_buffer* buffer = node->type == WLR_SCENE_NODE_BUFFER ? wlr_scene_buffer_from_node(node) : NULL;
    const bool over_black = buffer != NULL && buffer->over_black;
    if (over_black) {
      buffer->over_black = false;
    }
    scene_node_opaque_region(NULL, node, x, y, &region);
    if (over_black) {
      buffer->over_black = true;
    }
  }
  pixman_region32_t clip;
  pixman_region32_init(&clip);
  if (scene_node_local_clip(node, x, y, &clip)) {
    pixman_region32_intersect(&region, &region, &clip);
  }
  pixman_region32_fini(&clip);
  pixman_region32_union(out, out, &region);
  pixman_region32_fini(&region);
}

static bool scene_rect_covered_by_siblings(struct wlr_scene_rect* rect) {
  struct wlr_scene_node* node = &rect->node;
  if (node->parent == NULL) {
    return false;
  }
  pixman_region32_t opaque;
  pixman_region32_init(&opaque);
  for (struct wl_list* link = node->link.next; link != &node->parent->children; link = link->next) {
    struct wlr_scene_node* sibling = wl_container_of(link, sibling, link);
    scene_subtree_opaque_region(sibling, 0, 0, &opaque);
  }
  const pixman_box32_t box = {node->x, node->y, node->x + rect->width, node->y + rect->height};
  const bool covered = pixman_region32_contains_rectangle(&opaque, &box) == PIXMAN_REGION_IN;
  pixman_region32_fini(&opaque);
  return covered;
}

struct scene_update_data {
  const struct scene_effects* effects;
  pixman_region32_t* visible;
  const pixman_region32_t* update_region;
  // Backdrops of the blur nodes that this update covered or uncovered; they reach past update_region.
  pixman_region32_t* resample;
  struct wlr_box update_box;
  struct wl_list* outputs;
  bool calculate_visibility;
  bool restack_xwayland_surfaces;

#if WLR_HAS_XWAYLAND
  struct wlr_xwayland_surface* restack_above;
#endif
};

static uint32_t region_area(const pixman_region32_t* region) {
  uint32_t area = 0;

  int nrects;
  pixman_box32_t* rects = pixman_region32_rectangles(region, &nrects);
  for (int i = 0; i < nrects; ++i) {
    area += (rects[i].x2 - rects[i].x1) * (rects[i].y2 - rects[i].y1);
  }

  return area;
}

static void scale_region(pixman_region32_t* region, float scale, bool round_up) {
  wlr_region_scale(region, region, scale);

  if (round_up && floor(scale) != scale) {
    wlr_region_expand(region, region, 1);
  }
}

// A frame that shows a window on a plane of its own, and the picture of the rest of the desktop in the output's buffer.
// Regions and boxes are in buffer px.
struct plane_frame {
  enum wlr_scene_plane_layout layout;
  struct wlr_buffer* picture; // the output buffer that holds the picture, locked
  const struct render_list_entry* window;
  // WLR_SCENE_PLANE_UNDER: the entry on the primary plane, `window` or the opaque buffer under a video layer.
  const struct render_list_entry* primary;
  struct wlr_box box;     // of the window, or of the part of it a plane above the picture shows
  bool opaque;            // nothing below shows through what a plane shows of the window
  pixman_region32_t clip; // where the picture draws the window and what lies below it; it is clear or black elsewhere
  // Where the picture draws the window: outside `box`, and where a live blur reads it. Under the picture also where it
  // is translucent.
  pixman_region32_t draw;
  pixman_region32_t punch; // WLR_SCENE_PLANE_UNDER: where the picture clears the window's shape (its rounded corners)
};

struct render_data {
  enum wl_output_transform transform;
  float scale;
  // The scene's blur in this output's buffer px (blur_data_at_scale).
  struct blur_data blur_data;
  struct wlr_box logical;
  int trans_width, trans_height;
  // Physical translation into a capture, applied after output scaling/rotation.
  int capture_x, capture_y;
  bool full_capture;
  float audio[FX_AUDIO_VALUES];

  struct wlr_scene_output* output;
  bool hdr;

  struct wlr_render_pass* render_pass;
  pixman_region32_t damage;
  struct render_list_entry* entries;
  int entry_count;
  struct render_list_entry* fade_base;
  struct wlr_texture* fade_texture;
  pixman_region32_t fade_region;
  bool shadow_capture;
  // Rendering the composition captures read: composites use the capture role's
  // history and no display-only cache.
  bool effect_capture;
  // With effect_capture: in-place slots and output effects still draw.
  bool capture_keeps_effects;
  // With effect_capture: nodes excluded from captures are not drawn.
  bool hide_excluded;
  // An earlier composition this frame emitted output_sample.
  bool sampled_earlier;
  // Drawing the optimized blur source: buffers draw without their tint.
  bool optimized_source;
  // An opaque source-faded blur in entries and its drawn region (buffer coords); entries under it skip that region.
  // The scene keeps them visible: the cache's source capture draws them.
  struct render_list_entry* faded_entry;
  pixman_region32_t faded;
  // Replay native lower layers for blur without sampling or advancing feedback.
  const void* backdrop_group;
  const void* workspace_group;
  bool workspace_second, workspace_same;
  // The scene's effect state for this frame, NULL when it has none. Nothing may
  // add or remove slots while entries render: output_sample listeners run then.
  struct scene_effects* effects;
  // A transient effect draws on this output this frame: any scene-wide one, or a bounded one in the render list.
  bool transient_effects;
  // A persistent effect draws on this output this frame: veto scanout and keep effect buffers.
  bool persistent_visible;
  // A window has its own plane this frame; NULL when this pass draws everything.
  const struct plane_frame* planes;
  // The window over the output's corner tiles this frame, NULL for none. `corners_kept`: the tiles stand in for what
  // the entries under it draw there; otherwise they are saved when the walk reaches the window.
  struct render_list_entry* corner_entry;
  bool corners_kept;
  int animation_render_locks;
};

static void logical_to_buffer_coords(pixman_region32_t* region, const struct render_data* data, bool round_up) {
  enum wl_output_transform transform = wlr_output_transform_invert(data->transform);
  scale_region(region, data->scale, round_up);
  wlr_region_transform(region, region, transform, data->trans_width, data->trans_height);
  pixman_region32_translate(region, data->capture_x, data->capture_y);
}

static void output_to_buffer_coords(pixman_region32_t* damage, struct wlr_output* output) {
  int width, height;
  wlr_output_transformed_resolution(output, &width, &height);

  wlr_region_transform(damage, damage, wlr_output_transform_invert(output->transform), width, height);
}

static int scale_length(int length, int offset, float scale) {
  return round((offset + length) * scale) - round(offset * scale);
}

static void scale_box(struct wlr_box* box, float scale) {
  box->width = scale_length(box->width, box->x, scale);
  box->height = scale_length(box->height, box->y, scale);
  box->x = round(box->x * scale);
  box->y = round(box->y * scale);
}

static void transform_output_box(struct wlr_box* box, const struct render_data* data) {
  enum wl_output_transform transform = wlr_output_transform_invert(data->transform);
  bool touches_right = box->width > 0 && box->x + box->width == data->logical.width;
  bool touches_bottom = box->height > 0 && box->y + box->height == data->logical.height;
  scale_box(box, data->scale);

  // Effective resolution truncates the physical size divided by scale. When
  // that logical edge scales back one pixel short, give it the output's exact
  // physical edge. The output damage region remains the final clip.
  if (touches_right) {
    box->width = data->trans_width - box->x;
  }
  if (touches_bottom) {
    box->height = data->trans_height - box->y;
  }
  wlr_box_transform(box, box, transform, data->trans_width, data->trans_height);
  box->x += data->capture_x;
  box->y += data->capture_y;
}

// The node-local box (logical px) of `node` at output-local `x`, `y`, in untransformed render px: the node's own quad
// (transform_output_box) stretched over the node, so a box that fills the node lands on that quad's whole pixels.
static struct wlr_fbox node_local_to_quad(
    struct wlr_scene_node* node, int x, int y, struct wlr_fbox local, const struct render_data* data
) {
  struct wlr_box quad = {.x = x, .y = y};
  scene_node_get_size(node, &quad.width, &quad.height);
  const int width = quad.width;
  const int height = quad.height;
  const bool touches_right = width > 0 && x + width == data->logical.width;
  const bool touches_bottom = height > 0 && y + height == data->logical.height;
  scale_box(&quad, data->scale);
  if (touches_right) {
    quad.width = data->trans_width - quad.x;
  }
  if (touches_bottom) {
    quad.height = data->trans_height - quad.y;
  }
  const double sx = width > 0 ? (double)quad.width / width : data->scale;
  const double sy = height > 0 ? (double)quad.height / height : data->scale;
  return (struct wlr_fbox){quad.x + local.x * sx, quad.y + local.y * sy, local.width * sx, local.height * sy};
}

static struct wlr_box node_box_to_render(
    struct wlr_scene_node* node, int x, int y, struct wlr_box local, const struct render_data* data
) {
  const struct wlr_fbox f = node_local_to_quad(node, x, y, (struct wlr_fbox){local.x, local.y, local.width, local.height}, data);
  const int x1 = (int)round(f.x);
  const int y1 = (int)round(f.y);
  struct wlr_box box = {x1, y1, (int)round(f.x + f.width) - x1, (int)round(f.y + f.height) - y1};  wlr_box_transform(&box, &box, wlr_output_transform_invert(data->transform), data->trans_width, data->trans_height);
  box.x += data->capture_x;
  box.y += data->capture_y;
  return box;
}

static struct wlr_fbox node_fbox_to_render(
    int x, int y, struct wlr_fbox local, const struct render_data* data
) {
  // The enclosing damage box snaps to pixels independently of the moving outline.
  struct wlr_fbox box = {
      (x + local.x) * data->scale, (y + local.y) * data->scale, local.width * data->scale, local.height * data->scale};
  wlr_fbox_transform(&box, &box, wlr_output_transform_invert(data->transform), data->trans_width, data->trans_height);
  box.x += data->capture_x;
  box.y += data->capture_y;
  return box;
}

// Radians clockwise in render coords of a layout turn: an output turn keeps its sense, a flip mirrors it.
static float rotation_to_render(float rotation, const struct render_data* data) {
  return (data->transform & WL_OUTPUT_TRANSFORM_FLIPPED) != 0 ? -rotation : rotation;
}

static void scene_output_drop_corner_tiles(struct wlr_scene_output* scene_output) {
  if (scene_output->corners.tiles != NULL) {
    wl_list_remove(&scene_output->corners.renderer_destroy.link);
    wlr_texture_destroy(scene_output->corners.tiles);
    scene_output->corners.tiles = NULL;
  }
}

static void scene_output_handle_corners_renderer_destroy(struct wl_listener* listener, void* data) {
  struct wlr_scene_output* scene_output = wl_container_of(listener, scene_output, corners.renderer_destroy);
  scene_output_drop_corner_tiles(scene_output);
}

// How long a window that stopped changing keeps its corners from another window.
#define CORNERS_HOLD_MS 250

// `content`: the buffer whose new content is the whole change, or NULL.
static void scene_output_note_corners(
    struct wlr_scene_output* scene_output, const pixman_region32_t* damage, const struct wlr_scene_buffer* content
) {
  if (content != NULL && !fx_corner_radii_is_empty(&content->corners)) {
    const int64_t now = get_current_time_msec();
    if (content != scene_output->corners.window && now - scene_output->corners.content_ms > CORNERS_HOLD_MS) {
      scene_output_drop_corner_tiles(scene_output);
      scene_output->corners.window = content;
      scene_output->corners.content_frames = 0;
    }
    if (content == scene_output->corners.window) {
      scene_output->corners.content_ms = now;
      return;
    }
  }
  if (scene_output->corners.window != NULL) {
    pixman_region32_union(&scene_output->corners.changed, &scene_output->corners.changed, damage);
  }
}

// `on_plane`: buffer content damage of a node that is on a plane of its own. `backdrop`: a live blur can read the
// damaged pixels. `content`: see scene_output_note_corners.
static void scene_output_damage_from(
    struct wlr_scene_output* scene_output, const pixman_region32_t* damage, bool on_plane, bool backdrop,
    const struct wlr_scene_buffer* content
) {
  struct wlr_output* output = scene_output->output;

  pixman_region32_t clipped;
  pixman_region32_init(&clipped);
  pixman_region32_intersect_rect(&clipped, damage, 0, 0, output->width, output->height);

  if (!pixman_region32_empty(&clipped)) {
    wlr_output_schedule_frame(scene_output->output);
    scene_output_note_corners(scene_output, &clipped, on_plane ? NULL : content);
    if (on_plane) {
      // scene_output_note_planes gives the rings the part the next picture draws.
      pixman_region32_union(&scene_output->plane_content, &scene_output->plane_content, &clipped);
      scene_output->plane_content_backdrop |= backdrop;
    } else {
      wlr_damage_ring_add(&scene_output->damage_ring, &clipped);
      if (backdrop) {
        wlr_damage_ring_add(&scene_output->backdrop_damage_ring, &clipped);
      }
    }
    if (backdrop) {
      pixman_region32_union(&scene_output->pending_backdrop_damage, &scene_output->pending_backdrop_damage, &clipped);
      if (scene_output->frame_uncommitted) {
        pixman_region32_union(&scene_output->late_backdrop_damage, &scene_output->late_backdrop_damage, &clipped);
      }
    }

    pixman_region32_union(&scene_output->pending_commit_damage, &scene_output->pending_commit_damage, &clipped);
    if (scene_output->frame_uncommitted) {
      pixman_region32_union(&scene_output->late_commit_damage, &scene_output->late_commit_damage, &clipped);
    }
  }

  pixman_region32_fini(&clipped);
}

static void scene_output_damage(struct wlr_scene_output* scene_output, const pixman_region32_t* damage) {
  scene_output_damage_from(scene_output, damage, false, true, NULL);
}

static void scene_output_damage_whole(struct wlr_scene_output* scene_output) {
  struct wlr_output* output = scene_output->output;

  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, 0, 0, output->width, output->height);
  scene_output_damage(scene_output, &damage);
  pixman_region32_fini(&damage);
}

static void scene_output_program_damage(
    struct wlr_output* output, const pixman_region32_t* damage, void* data
) {
  (void)output;
  struct wlr_scene_output* scene_output = data;
  scene_output_damage_from(scene_output, damage, false, false, NULL);
}

static void scene_note_layout_change(struct wlr_scene* scene, const pixman_region32_t* region) {
  struct wlr_scene_output* scene_output;
  wl_list_for_each(scene_output, &scene->outputs, link) {
    int width, height;
    wlr_output_effective_resolution(scene_output->output, &width, &height);
    struct pixman_box32 box = {scene_output->x, scene_output->y, scene_output->x + width, scene_output->y + height};
    if (pixman_region32_contains_rectangle(region, &box) != PIXMAN_REGION_OUT) {
      scene_output->layout_serial++;
    }
  }
}

static void scene_damage_outputs_from(struct wlr_scene* scene, const pixman_region32_t* damage, bool backdrop) {
  if (pixman_region32_empty(damage)) {
    return;
  }
  scene_note_layout_change(scene, damage);

  struct wlr_scene_output* scene_output;
  wl_list_for_each(scene_output, &scene->outputs, link) {
    pixman_region32_t output_damage;
    pixman_region32_init(&output_damage);
    pixman_region32_copy(&output_damage, damage);
    pixman_region32_translate(&output_damage, -scene_output->x, -scene_output->y);
    scale_region(&output_damage, scene_output->output->scale, true);
    output_to_buffer_coords(&output_damage, scene_output->output);
    scene_output_damage_from(scene_output, &output_damage, false, backdrop, NULL);
    pixman_region32_fini(&output_damage);
  }
}

static void scene_damage_outputs(struct wlr_scene* scene, const pixman_region32_t* damage) {
  scene_damage_outputs_from(scene, damage, true);
}

static void update_node_update_outputs(
    struct wlr_scene_node* node, struct wl_list* outputs, struct wlr_scene_output* ignore,
    struct wlr_scene_output* force
) {
  if (node->type != WLR_SCENE_NODE_BUFFER) {
    return;
  }

  struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);

  uint32_t largest_overlap = 0;
  struct wlr_scene_output* old_primary_output = scene_buffer->primary_output;
  scene_buffer->primary_output = NULL;

  size_t count = 0;
  uint64_t active_outputs = 0;

  if (!pixman_region32_empty(&node->visible)) {
    struct wlr_scene_output* scene_output;

    // Compute the region covered by all outputs, then intersect with the
    // node's visible region
    pixman_region32_t visible;
    pixman_region32_init(&visible);
    wl_list_for_each(scene_output, outputs, link) {
      int width, height;
      wlr_output_effective_resolution(scene_output->output, &width, &height);
      pixman_region32_union_rect(&visible, &visible, scene_output->x, scene_output->y, width, height);
    }
    pixman_region32_intersect(&visible, &visible, &node->visible);
    uint32_t visible_area = region_area(&visible);
    pixman_region32_fini(&visible);

    // let's update the outputs in two steps:
    //  - the primary outputs
    //  - the enter/leave signals
    // This ensures that the enter/leave signals can rely on the primary output
    // to have a reasonable value. Otherwise, they may get a value that's in
    // the middle of a calculation.
    wl_list_for_each(scene_output, outputs, link) {
      if (scene_output == ignore) {
        continue;
      }

      if (!scene_output->output->enabled) {
        continue;
      }

      struct wlr_box output_box = {
          .x = scene_output->x,
          .y = scene_output->y,
      };
      wlr_output_effective_resolution(scene_output->output, &output_box.width, &output_box.height);

      pixman_region32_t intersection;
      pixman_region32_init(&intersection);
      pixman_region32_intersect_rect(
          &intersection, &node->visible, output_box.x, output_box.y, output_box.width, output_box.height
      );
      uint32_t overlap = region_area(&intersection);
      pixman_region32_fini(&intersection);

      // If the overlap accounts for 10% of the visible node area or less,
      // ignore this output
      if (overlap > 0.1 * visible_area) {
        if (overlap >= largest_overlap) {
          largest_overlap = overlap;
          scene_buffer->primary_output = scene_output;
        }

        active_outputs |= 1ull << scene_output->index;
        count++;
      }
    }
  }

  uint64_t old_active = scene_buffer->active_outputs;
  scene_buffer->active_outputs = active_outputs;

  struct wlr_scene_output* scene_output;
  wl_list_for_each(scene_output, outputs, link) {
    uint64_t mask = 1ull << scene_output->index;
    bool intersects = active_outputs & mask;
    bool intersects_before = old_active & mask;

    if (intersects && !intersects_before) {
      wl_signal_emit_mutable(&scene_buffer->events.output_enter, scene_output);
    } else if (!intersects && intersects_before) {
      wl_signal_emit_mutable(&scene_buffer->events.output_leave, scene_output);
    }
  }

  // if there are active outputs on this node, we should always have a primary
  // output
  assert(!scene_buffer->active_outputs || scene_buffer->primary_output);

  if ((old_active == 0) != (active_outputs == 0)) {
    wl_signal_emit_mutable(&scene_node_get_root(node)->events.buffer_visibility, scene_buffer);
  }

  // Skip output update event if nothing was updated
  if (old_active == active_outputs
      && (!force || ((1ull << force->index) & ~active_outputs))
      && old_primary_output == scene_buffer->primary_output) {
    return;
  }

  struct wlr_scene_output* outputs_array[64];
  struct wlr_scene_outputs_update_event event = {
      .active = outputs_array,
      .size = count,
  };

  size_t i = 0;
  wl_list_for_each(scene_output, outputs, link) {
    if (~active_outputs & (1ull << scene_output->index)) {
      continue;
    }

    assert(i < count);
    outputs_array[i++] = scene_output;
  }

  wl_signal_emit_mutable(&scene_buffer->events.outputs_update, &event);
}

#if WLR_HAS_XWAYLAND
static struct wlr_xwayland_surface* scene_node_try_get_managed_xwayland_surface(struct wlr_scene_node* node) {
  if (node->type != WLR_SCENE_NODE_BUFFER) {
    return NULL;
  }

  struct wlr_scene_buffer* buffer_node = wlr_scene_buffer_from_node(node);
  struct wlr_scene_surface* surface_node = wlr_scene_surface_try_from_buffer(buffer_node);
  if (!surface_node) {
    return NULL;
  }

  struct wlr_xwayland_surface* xwayland_surface = wlr_xwayland_surface_try_from_wlr_surface(surface_node->surface);
  if (!xwayland_surface || xwayland_surface->override_redirect) {
    return NULL;
  }

  return xwayland_surface;
}

static void restack_xwayland_surface(struct wlr_scene_node* node, struct wlr_box* box, struct scene_update_data* data) {
  struct wlr_xwayland_surface* xwayland_surface = scene_node_try_get_managed_xwayland_surface(node);
  if (!xwayland_surface) {
    return;
  }

  // ensure this node is entirely inside the update region. If not, we can't
  // restack this node since we're not considering the whole thing.
  if (wlr_box_contains_box(&data->update_box, box)) {
    if (data->restack_above) {
      wlr_xwayland_surface_restack(xwayland_surface, data->restack_above, XCB_STACK_MODE_BELOW);
    } else {
      wlr_xwayland_surface_restack(xwayland_surface, NULL, XCB_STACK_MODE_ABOVE);
    }
  }

  data->restack_above = xwayland_surface;
}
#endif

// The node samples the cached bottom-layer blur this frame instead of blurring the live content under it.
static bool blur_samples_cache(const struct wlr_scene_blur* blur) {
  return blur->should_only_blur_bottom_layer || (blur->adaptive && blur->use_cache);
}

// The node draws blur this frame; matches should_blur_node_extend_damage, which sets up the offscreen buffers.
// Glass draws its tint, rim and lens even when its strength leaves no blur pass.
static bool blur_node_is_glass(const struct wlr_scene_blur* blur) {
  return blur->glass.on || blur->liquid > 0.0f || blur->rim > 0.0f || blur->tint_mix[3] > 0.0f;
}

// At alpha 0 the node shows nothing; one that samples still needs its draw for the probe.
static bool blur_node_faded_out(const struct wlr_scene_blur* blur) {
  return blur->alpha <= 0.0f && !blur->backdrop_sampling;
}

static bool blur_node_draws(const struct wlr_scene_blur* blur, const struct blur_data* scene_blur_data) {
  if (blur->probe_only) {
    return blur->backdrop_sampling;
  }
  if (blur_samples_cache(blur) && blur->strength == 1.0) {
    return true;
  }
  struct blur_data blur_data = blur_data_apply_strength(scene_blur_data, blur->strength);
  return is_scene_blur_enabled(&blur_data) || blur_node_is_glass(blur);
}

// The strength a blur node draws at on an output of `scale`: role glass sets its blur in logical px, and the node's
// strength fades it.
static float blur_node_strength(const struct wlr_scene_blur* blur, const struct blur_data* scene_blur_data, float scale) {
  if (!blur->glass.on) {
    return blur->strength;
  }
  return blur_data_strength_for_sigma(scene_blur_data, blur->glass.blur * blur->strength * scale * blur->content_scale);
}

// How far, in px at `scale`, a glass node's edge reads its backdrop away from the pixel it draws.
static int scene_blur_lens_reach(struct wlr_scene_blur* blur, float scale) {
  int width = blur->liquid_box.width;
  int height = blur->liquid_box.height;
  if (wlr_box_empty(&blur->liquid_box)) {
    scene_node_get_size(&blur->node, &width, &height);
  }
  if (blur->glass.on) {
    const float side = blur->shape_spread > 0.0f ? blur->shape_thickness : fminf((float)width, (float)height);
    return fx_glass_reach(&blur->glass, side * scale, scale * blur->content_scale);
  }
  return fx_lens_reach(fminf((float)width, (float)height) * scale, blur->liquid, blur->lens,
                       scale * blur->content_scale);
}

// How far, in buffer px, a blur node reads around a pixel it draws.
struct blur_reads {
  int blur; // its kernel, for every pixel
  int lens; // further, for the pixels of a bent edge
};

// What a node that blurs the live scene reads on an output of `scale`. `blur_data`, the scene's, becomes the blur the
// node runs: at its own strength, and role glass with its own passes.
static struct blur_reads blur_node_reads(struct wlr_scene_blur* blur, struct blur_data* blur_data, float scale) {
  const float strength = blur_node_strength(blur, blur_data, scale);
  if (strength < 1.0f) {
    *blur_data = blur_data_apply_strength(blur_data, strength);
  }
  struct blur_reads reads = {0};
  if (!blur->probe_only) {
    // A bezel pixel reads the backdrop up to the lens reach away (inward, or outward for the lens layer).
    reads.lens = scene_blur_lens_reach(blur, scale);
    if (blur->glass.on) {
      *blur_data = blur_data_role_glass_live(blur_data);
    }
  }
  reads.blur = is_scene_blur_enabled(blur_data) ? blur_data_reach(blur_data) : 0;
  return reads;
}

// How far, in layout px, a glass node's edge reads its backdrop away from the pixel it draws, on any output.
static int scene_blur_lens_reach_logical(struct wlr_scene* scene, struct wlr_scene_blur* blur) {
  int reach = 0;
  struct wlr_scene_output* scene_output;
  wl_list_for_each(scene_output, &scene->outputs, link) {
    const float scale = scene_output->output->scale;
    if (scale > 0.0f) {
      const int output_reach = (int)ceilf((float)scene_blur_lens_reach(blur, scale) / scale);
      if (output_reach > reach) {
        reach = output_reach;
      }
    }
  }
  return reach;
}

// Adds the part of the optimized cache that every enabled blur node samples (pending is grown by the blur's reach when
// marked): its visible part, and what a bent edge reads from there, for role glass only inside the node. A node hidden
// under an opaque window (a bar island under fullscreen video) needs no cache until it shows again. `above` turns true
// at the cache node: adaptive glass below it (a desktop widget) blurs what is under it live and never samples the cache.
static void scene_blur_cache_consumers(
    struct wlr_scene* scene, const struct wlr_scene_optimized_blur* cache, struct wlr_scene_node* node, int x, int y,
    bool* above, pixman_region32_t* out
) {
  if (node == &cache->node) {
    *above = true;
    return;
  }
  if (!node->enabled) {
    return;
  }
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
      scene_blur_cache_consumers(scene, cache, child, x + child->x, y + child->y, above, out);
    }
  } else if (node->type == WLR_SCENE_NODE_BLUR) {
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    if (!blur->should_only_blur_bottom_layer && !(blur->adaptive && *above)) {
      return;
    }
    pixman_region32_t reads;
    pixman_region32_init(&reads);
    pixman_region32_copy(&reads, &node->visible);
    if (pixman_region32_not_empty(&reads)) {
      const int reach = scene_blur_lens_reach_logical(scene, blur);
      if (blur->glass.on) {
        struct wlr_box box = {.x = x, .y = y};
        scene_node_get_size(node, &box.width, &box.height);
        pixman_region32_t flat;
        pixman_region32_init(&flat);
        fx_glass_expand_reads(&reads, &flat, reach, &box);
        pixman_region32_fini(&flat);
      } else if (blur->lens > 0.0f && reach > 0) {
        wlr_region_expand(&reads, &reads, reach);
      }
    }
    pixman_region32_union(out, out, &reads);
    pixman_region32_fini(&reads);
  }
}

// How far, in layout pixels, a change reaches into the cache on any output.
static int scene_blur_reach_at(struct wlr_scene* scene, float strength) {
  struct blur_data applied = blur_data_apply_strength(&scene->blur_data, strength);
  int reach = blur_data_reach(&applied);
  struct wlr_scene_output* scene_output;
  wl_list_for_each(scene_output, &scene->outputs, link) {
    const float scale = scene_output->output->scale;
    if (scale > 0.0f) {
      const struct blur_data scaled = blur_data_at_scale(&scene->blur_data, scale);
      applied = blur_data_apply_strength(&scaled, strength);
      const int output_reach = (int)ceilf(blur_data_reach(&applied) / scale);
      if (output_reach > reach) {
        reach = output_reach;
      }
    }
  }
  return reach;
}

static int scene_blur_reach(struct wlr_scene* scene) { return scene_blur_reach_at(scene, 1.0f); }

// Whether an enabled blur in this subtree that can blur live content reaches `damage` (layout px). A blur that may
// switch to its cache counts, and so does one an opaque node hides: both can change before the frame is drawn.
static bool scene_live_blur_reads(
    struct wlr_scene* scene, struct wlr_scene_node* node, int x, int y, const pixman_box32_t* damage
) {
  if (!node->enabled) {
    return false;
  }
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
      if (scene_live_blur_reads(scene, child, x + child->x, y + child->y, damage)) {
        return true;
      }
    }
    return false;
  }
  if (node->type != WLR_SCENE_NODE_BLUR) {
    return false;
  }
  struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
  if (blur->should_only_blur_bottom_layer) {
    return false;
  }
  const int reach = scene_blur_reach(scene) + scene_blur_lens_reach_logical(scene, blur) + 1;
  return damage->x1 < x + blur->width + reach
      && damage->x2 > x - reach
      && damage->y1 < y + blur->height + reach
      && damage->y2 > y - reach;
}

// Whether a change of `node` inside `damage` (layout px) can show through a live blur: one above the node, or in its
// own subtree.
static bool scene_damage_is_backdrop(struct wlr_scene_node* node, const pixman_region32_t* damage) {
  if (pixman_region32_empty(damage)) {
    return false;
  }
  const pixman_box32_t* box = pixman_region32_extents(damage);
  struct wlr_scene* scene = scene_node_get_root(node);
  int x, y;
  wlr_scene_node_coords(node, &x, &y);
  if (node->type == WLR_SCENE_NODE_TREE && scene_live_blur_reads(scene, node, x, y, box)) {
    return true;
  }
  for (; node->parent != NULL; node = &node->parent->node) {
    x -= node->x;
    y -= node->y;
    const struct wl_list* children = &node->parent->children;
    for (struct wl_list* link = node->link.next; link != children; link = link->next) {
      struct wlr_scene_node* above = wl_container_of(link, above, link);
      if (scene_live_blur_reads(scene, above, x + above->x, y + above->y, box)) {
        return true;
      }
    }
  }
  return false;
}

static void scene_update_region(struct wlr_scene* scene, const pixman_region32_t* update_region);

static const pixman_region32_t* optimized_blur_consumers(struct wlr_scene_optimized_blur* blur) {
  struct wlr_scene* scene = scene_node_get_root(&blur->node);
  if (!blur->consumers_valid || blur->consumers_serial != scene->update_serial) {
    pixman_region32_clear(&blur->consumers);
    bool above = false;
    scene_blur_cache_consumers(scene, blur, &scene->tree.node, 0, 0, &above, &blur->consumers);
    blur->consumers_serial = scene->update_serial;
    blur->consumers_valid = true;
  }
  return &blur->consumers;
}

// Layout coordinates the cache must re-render now: the whole node when it is dirty, else the pending
// parts that a blur node samples and the blocks around them. Returns whether that is not empty.
static bool optimized_blur_work(struct wlr_scene_optimized_blur* blur, pixman_region32_t* work) {
  pixman_region32_clear(work);
  int x, y;
  if (!wlr_scene_node_coords(&blur->node, &x, &y)) {
    return false;
  }
  if (blur->dirty) {
    pixman_region32_union_rect(work, work, x, y, blur->width, blur->height);
    return true;
  }
  if (!pixman_region32_not_empty(&blur->pending)) {
    return false;
  }
  pixman_region32_union(work, optimized_blur_consumers(blur), &blur->ahead);
  pixman_region32_intersect(work, work, &blur->pending);
  return pixman_region32_not_empty(work);
}

// Layout px. A part of any size costs a redraw of all that its blur reaches, so glass that slides over a stale cache
// takes it in blocks, not in a new strip each frame.
#define OPTIMIZED_BLUR_BLOCK 128

static void optimized_blur_look_ahead(struct wlr_scene_output* scene_output, struct wlr_scene_optimized_blur* blur) {
  pixman_region32_clear(&blur->ahead);
  if (!blur->node.enabled || blur->dirty || !pixman_region32_not_empty(&blur->pending)) {
    return;
  }
  struct wlr_box shown = {.x = scene_output->x, .y = scene_output->y};
  wlr_output_effective_resolution(scene_output->output, &shown.width, &shown.height);
  pixman_region32_t work, blocks;
  pixman_region32_init(&work);
  pixman_region32_init(&blocks);
  optimized_blur_work(blur, &work);
  pixman_region32_intersect_rect(&work, &work, shown.x, shown.y, shown.width, shown.height);
  int count = 0;
  const pixman_box32_t* parts = pixman_region32_rectangles(&work, &count);
  for (int i = 0; i < count; i++) {
    const int x1 = (parts[i].x1 - shown.x) / OPTIMIZED_BLUR_BLOCK * OPTIMIZED_BLUR_BLOCK;
    const int y1 = (parts[i].y1 - shown.y) / OPTIMIZED_BLUR_BLOCK * OPTIMIZED_BLUR_BLOCK;
    const int x2 = (parts[i].x2 - shown.x + OPTIMIZED_BLUR_BLOCK - 1) / OPTIMIZED_BLUR_BLOCK * OPTIMIZED_BLUR_BLOCK;
    const int y2 = (parts[i].y2 - shown.y + OPTIMIZED_BLUR_BLOCK - 1) / OPTIMIZED_BLUR_BLOCK * OPTIMIZED_BLUR_BLOCK;
    pixman_region32_union_rect(&blocks, &blocks, shown.x + x1, shown.y + y1, x2 - x1, y2 - y1);
  }
  pixman_region32_intersect_rect(&blocks, &blocks, shown.x, shown.y, shown.width, shown.height);
  pixman_region32_intersect(&blocks, &blocks, &blur->pending);
  pixman_region32_copy(&blur->ahead, &blocks);
  pixman_region32_fini(&blocks);
  pixman_region32_fini(&work);
}

static bool optimized_blur_needs_render(struct wlr_scene_optimized_blur* blur) {
  pixman_region32_t work;
  pixman_region32_init(&work);
  const bool needed = optimized_blur_work(blur, &work);
  pixman_region32_fini(&work);
  return needed;
}

static bool scene_node_update_iterator(
    struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* acc_clip, void* _data
) {
  struct scene_update_data* data = _data;

  struct wlr_box box = {.x = lx, .y = ly};
  scene_node_get_size(node, &box.width, &box.height);

  // Occluders never cull a persistent effect's input, which its program may sample anywhere.
  // A fully covered window with a persistent effect keeps its output membership and frame callbacks.
  struct scene_animation* animation = NULL;
  if (data->effects != NULL && data->effects->persistent > 0) {
    animation = effect_over_node(node);
  }
  const bool keep_input = animation != NULL && animation->persistent;

  if (node->type == WLR_SCENE_NODE_BLUR && data->calculate_visibility && node->enabled) {
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    pixman_region32_subtract(&blur->uncovered, &blur->uncovered, data->update_region);
    pixman_region32_union(&blur->uncovered, &blur->uncovered, keep_input ? data->update_region : data->visible);
    pixman_region32_intersect_rect(&blur->uncovered, &blur->uncovered, box.x, box.y, box.width, box.height);
    if (acc_clip != NULL) {
      pixman_region32_intersect(&blur->uncovered, &blur->uncovered, acc_clip);
    }

    // A live blur that shows samples what is under its box, plus the kernel reach: opaque nodes above it (a menu's own
    // rows) must not cull that content, or the blur reads the last frame's pixels there and smears them back in.
    const bool keeps_backdrop = !blur_node_faded_out(blur) && !blur_samples_cache(blur)
        && pixman_region32_not_empty(&blur->uncovered);
    if (keeps_backdrop || blur->keeps_backdrop) {
      const int reach = scene_blur_reach(scene_node_get_root(node));
      pixman_region32_t sampled;
      pixman_region32_init_rect(&sampled, box.x - reach, box.y - reach, box.width + 2 * reach, box.height + 2 * reach);
      if (keeps_backdrop != blur->keeps_backdrop) {
        pixman_region32_union(data->resample, data->resample, &sampled);
      }
      if (keeps_backdrop) {
        pixman_region32_intersect(&sampled, &sampled, data->update_region);
        pixman_region32_union(data->visible, data->visible, &sampled);
      }
      pixman_region32_fini(&sampled);
    }
    blur->keeps_backdrop = keeps_backdrop;
  }

  pixman_region32_subtract(&node->visible, &node->visible, data->update_region);
  pixman_region32_union(&node->visible, &node->visible, keep_input ? data->update_region : data->visible);
  if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
    // The cache is drawn where it re-renders now, also under an opaque window. The nodes below stay culled there:
    // its capture draws them whatever their visibility, and a covered surface must not be told that it shows.
    pixman_region32_t work;
    pixman_region32_init(&work);
    if (optimized_blur_work(wlr_scene_optimized_blur_from_node(node), &work)) {
      pixman_region32_intersect(&work, &work, data->update_region);
      pixman_region32_union(&node->visible, &node->visible, &work);
    }
    pixman_region32_fini(&work);
  }
  pixman_region32_intersect_rect(&node->visible, &node->visible, lx, ly, box.width, box.height);

  if (acc_clip != NULL) {
    // An ancestor tree clips this node. Folding the clip into the visible
    // region contains rendering, damage, output membership, frame callbacks
    // and dmabuf feedback in one place.
    pixman_region32_intersect(&node->visible, &node->visible, acc_clip);
  }

  if (data->calculate_visibility) {
    pixman_region32_t opaque;
    pixman_region32_init(&opaque);
    scene_node_opaque_region(data->effects, node, lx, ly, &opaque);
    if (acc_clip != NULL) {
      // Clipped away opaque content must not cull nodes below it.
      pixman_region32_intersect(&opaque, &opaque, acc_clip);
    }
    pixman_region32_subtract(data->visible, data->visible, &opaque);
    pixman_region32_fini(&opaque);
  }

  update_node_update_outputs(node, data->outputs, NULL, NULL);
#if WLR_HAS_XWAYLAND
  if (data->restack_xwayland_surfaces) {
    restack_xwayland_surface(node, &box, data);
  }
#endif

  return false;
}

static void scene_node_visibility(struct wlr_scene_node* node, pixman_region32_t* visible) {
  if (!node->enabled) {
    return;
  }

  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) { scene_node_visibility(child, visible); }
    return;
  }

  pixman_region32_union(visible, visible, &node->visible);
}

bool wlr_scene_node_visible_in_box(struct wlr_scene_node* node, const struct wlr_box* box) {
  if (node == NULL) {
    return false;
  }
  pixman_region32_t visible;
  pixman_region32_init(&visible);
  scene_node_visibility(node, &visible);
  pixman_region32_intersect_rect(&visible, &visible, box->x, box->y, box->width, box->height);
  const bool result = pixman_region32_not_empty(&visible);
  pixman_region32_fini(&visible);
  return result;
}

static void scene_node_bounds(struct wlr_scene_node* node, int x, int y, pixman_region32_t* visible) {
  if (!node->enabled) {
    return;
  }

  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) {
      scene_node_bounds(child, x + child->x, y + child->y, visible);
    }
    return;
  }

  int width, height;
  scene_node_get_size(node, &width, &height);
  pixman_region32_union_rect(visible, visible, x, y, width, height);
}

bool wlr_scene_node_effect_bounds(struct wlr_scene_node* node, struct wlr_box* box) {
  pixman_region32_t bounds;
  pixman_region32_init(&bounds);
  scene_node_bounds(node, 0, 0, &bounds);
  const bool drawn = pixman_region32_not_empty(&bounds);
  const pixman_box32_t* extents = pixman_region32_extents(&bounds);
  *box = drawn ? (struct wlr_box){extents->x1, extents->y1, extents->x2 - extents->x1, extents->y2 - extents->y1}
               : (struct wlr_box){0};
  pixman_region32_fini(&bounds);
  return drawn;
}

static bool node_belongs_to(struct wlr_scene_node* node, struct wlr_scene_node* ancestor);

// True when `node`'s root-level ancestor sorts above `layer` among the scene
// root's children. Children list order is bottom to top (raise_to_top appends),
// so meeting the layer before the ancestor means the ancestor is above it.
static bool node_above_layer(struct wlr_scene_node* node, struct wlr_scene_tree* layer) {
  struct wlr_scene* scene = scene_node_get_root(node);
  struct wlr_scene_node* top = node;
  while (top->parent != NULL && top->parent != &scene->tree) {
    top = &top->parent->node;
  }
  struct wlr_scene_node* child;
  wl_list_for_each(child, &scene->tree.children, link) {
    if (child == top) {
      return false;
    }
    if (child == &layer->node) {
      return true;
    }
  }
  return false;
}

static bool transient_ancestor(struct wlr_scene_node* node) {
  for (struct wlr_scene_tree* parent = node->parent; parent != NULL; parent = parent->node.parent) {
    struct scene_animation* animation = scene_animation_get(&parent->node);
    if (animation != NULL && (animation->transient || animation->bounded)) {
      return true;
    }
  }
  return false;
}

// Creates, positions, or removes the light proxy for a border slot. Called
// whenever the slot, the layer, or the node's placement changes. Under a
// transient ancestor the proxy and its cache stay, disabled.
static void scene_light_sync(struct scene_effects* effects, struct scene_animation* animation) {
  struct fx_effect_shader* shader = animation->shaders[FX_SLOT_BORDER_EFFECT];
  const struct fx_animation_parameters* parameters = &animation->parameters[FX_SLOT_BORDER_EFFECT];
  int lx, ly;
  const bool wanted = effects != NULL
      && effects->light_layer != NULL
      && shader != NULL
      && shader->renderer != NULL
      && parameters->light.enabled
      && parameters->light.intensity > 0
      && parameters->light.spread > 0
      && wlr_scene_node_coords(animation->node, &lx, &ly)
      && !node_above_layer(animation->node, effects->light_layer);
  if (wanted && transient_ancestor(animation->node)) {
    if (animation->light != NULL) {
      wlr_scene_node_set_enabled(&animation->light->rect->node, false);
    }
    return;
  }
  pixman_region32_t bounds;
  pixman_region32_init(&bounds);
  if (wanted) {
    scene_node_bounds(animation->node, lx, ly, &bounds);
  }
  if (pixman_region32_empty(&bounds)) {
    pixman_region32_fini(&bounds);
    scene_light_remove(animation);
    return;
  }
  struct scene_light* light = animation->light;
  if (light == NULL) {
    light = calloc(1, sizeof(*light));
    if (light == NULL) {
      pixman_region32_fini(&bounds);
      return;
    }
    // The rect only tracks visibility and damage; the addon renders in its place.
    const float color[4] = {0, 0, 0, 0.5f};
    light->rect = wlr_scene_rect_create(effects->light_layer, 1, 1, color);
    if (light->rect == NULL) {
      free(light);
      pixman_region32_fini(&bounds);
      return;
    }
    light->rect->accepts_input = false;
    light->source = animation;
    wlr_addon_init(&light->addon, &light->rect->node.addons, &scene_light_impl, &scene_light_impl);
    animation->light = light;
  }
  if (light->cache == NULL || light->cache->renderer != shader->renderer) {
    fx_effect_light_cache_destroy(light->cache);
    light->cache = fx_effect_light_cache_create(shader->renderer);
  }
  const pixman_box32_t* extents = pixman_region32_extents(&bounds);
  const int margin = (int)ceilf(parameters->light.spread * 2 + 8) + animation_expand(animation);
  int layer_x, layer_y;
  wlr_scene_node_coords(&effects->light_layer->node, &layer_x, &layer_y);
  wlr_scene_node_set_position(&light->rect->node, extents->x1 - margin - layer_x, extents->y1 - margin - layer_y);
  wlr_scene_rect_set_size(light->rect, extents->x2 - extents->x1 + 2 * margin, extents->y2 - extents->y1 + 2 * margin);
  wlr_scene_node_set_enabled(&light->rect->node, true);
  pixman_region32_fini(&bounds);
}

// Re-places the lights of border slots on, above, or inside `node`, and every
// light when `node` is the light layer.
static void scene_lights_sync(struct scene_effects* effects, struct wlr_scene_node* node) {
  if (effects == NULL || effects->persistent == 0) {
    return;
  }
  const bool layer = effects->light_layer != NULL && node == &effects->light_layer->node;
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    if ((animation->light != NULL || animation->parameters[FX_SLOT_BORDER_EFFECT].light.enabled)
        && (layer || node_belongs_to(animation->node, node) || node_belongs_to(node, animation->node))) {
      scene_light_sync(effects, animation);
    }
  }
}

static void scene_effects_light_layer_destroy(struct wl_listener* listener, void* data) {
  struct scene_effects* effects = wl_container_of(listener, effects, light_layer_destroy);
  wl_list_remove(&effects->light_layer_destroy.link);
  effects->light_layer = NULL;
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) { scene_light_remove(animation); }
  if (wl_list_empty(&effects->animations)) {
    scene_effects_destroy(&effects->addon);
  }
}

void wlr_scene_set_effect_light_layer(struct wlr_scene* scene, struct wlr_scene_tree* layer) {
  struct scene_effects* effects = scene_effects_get(scene, layer != NULL);
  if (effects == NULL || effects->light_layer == layer) {
    return;
  }
  struct scene_animation* animation;
  if (effects->light_layer != NULL) {
    wl_list_remove(&effects->light_layer_destroy.link);
    wl_list_for_each(animation, &effects->animations, link) { scene_light_remove(animation); }
  }
  effects->light_layer = layer;
  if (layer == NULL) {
    if (wl_list_empty(&effects->animations)) {
      scene_effects_destroy(&effects->addon);
    }
    return;
  }
  effects->light_layer_destroy.notify = scene_effects_light_layer_destroy;
  wl_signal_add(&layer->node.events.destroy, &effects->light_layer_destroy);
  wl_list_for_each(animation, &effects->animations, link) { scene_light_sync(effects, animation); }
}

static void scene_update_region(struct wlr_scene* scene, const pixman_region32_t* update_region) {
  // Visibility changes which blur nodes sample the optimized cache.
  scene->update_serial++;
  scene->hit_serial++;
  pixman_region32_t visible;
  pixman_region32_init(&visible);
  pixman_region32_copy(&visible, update_region);
  pixman_region32_t resample;
  pixman_region32_init(&resample);

  struct pixman_box32* region_box = pixman_region32_extents(update_region);
  struct scene_update_data data = {
      .effects = scene_effects_get(scene, false),
      .visible = &visible,
      .update_region = update_region,
      .resample = &resample,
      .update_box =
          {
              .x = region_box->x1,
              .y = region_box->y1,
              .width = region_box->x2 - region_box->x1,
              .height = region_box->y2 - region_box->y1,
          },
      .outputs = &scene->outputs,
      .calculate_visibility = scene->calculate_visibility,
      .restack_xwayland_surfaces = scene->restack_xwayland_surfaces,
  };

  // update node visibility and output enter/leave events
  scene_nodes_in_box(&scene->tree.node, &data.update_box, scene_node_update_iterator, &data);
  pixman_region32_fini(&visible);

  // A backdrop's change can only cover or uncover blur nodes below it, so this ends.
  pixman_region32_subtract(&resample, &resample, update_region);
  if (pixman_region32_not_empty(&resample)) {
    scene_update_region(scene, &resample);
  }
  pixman_region32_fini(&resample);
}

static void
scene_node_cleanup_when_disabled(struct wlr_scene_node* node, bool xwayland_restack, struct wl_list* outputs) {
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) {
      if (!child->enabled) {
        continue;
      }

      scene_node_cleanup_when_disabled(child, xwayland_restack, outputs);
    }
    return;
  }

  pixman_region32_clear(&node->visible);
  if (node->type == WLR_SCENE_NODE_BLUR) {
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    pixman_region32_clear(&blur->uncovered);
    blur->keeps_backdrop = false;
  }
  update_node_update_outputs(node, outputs, NULL, NULL);

#if WLR_HAS_XWAYLAND
  if (xwayland_restack) {
    struct wlr_xwayland_surface* xwayland_surface = scene_node_try_get_managed_xwayland_surface(node);
    if (!xwayland_surface || !xwayland_surface->surface->mapped) {
      return;
    }

    wlr_xwayland_surface_restack(xwayland_surface, NULL, XCB_STACK_MODE_BELOW);
  }
#endif
}

// The largest expand among the enabled descendants of `node`.
static int scene_subtree_effect_expand(struct wlr_scene_node* node) {
  if (node->type != WLR_SCENE_NODE_TREE) {
    return 0;
  }
  int expand = 0;
  struct wlr_scene_node* child;
  wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
    if (!child->enabled) {
      continue;
    }
    struct scene_animation* animation = scene_animation_get(child);
    const int own = animation != NULL ? animation_expand(animation) : 0;
    const int nested = scene_subtree_effect_expand(child);
    expand = own > expand ? own : expand;
    expand = nested > expand ? nested : expand;
  }
  return expand;
}

static int scene_node_effect_expand(struct wlr_scene_node* node) {
  int expand = 0;
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_animation* animation = scene_animation_get(node);
    if (animation != NULL) {
      const int own = animation_expand(animation);
      expand = own > expand ? own : expand;
    }
  }
  return expand;
}

// The largest expand margin any slot in the scene draws past its node's bounds.
static int scene_effects_max_expand(struct scene_effects* effects) {
  int expand = 0;
  if (effects == NULL) {
    return expand;
  }
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    const int own = animation_expand(animation);
    expand = own > expand ? own : expand;
  }
  return expand;
}

// The node's own, its ancestors', and its descendants' expand margins: everything drawn past its bounds.
static int scene_node_drawn_expand(struct wlr_scene_node* node) {
  TRACY_ZONE_START_N("scene_node_drawn_expand");
  const int own = scene_node_effect_expand(node);
  const int nested = scene_subtree_effect_expand(node);
  TRACY_ZONE_END;
  return own > nested ? own : nested;
}

int wlr_scene_node_animation_expand(struct wlr_scene_node* node) {
  struct scene_animation* animation = scene_animation_get(node);
  return animation != NULL ? animation_expand(animation) : 0;
}

static void scene_batch_damage(struct wlr_scene* scene, const pixman_region32_t* damage, bool backdrop) {
  pixman_region32_union(&scene->batch_damage, &scene->batch_damage, damage);
  if (backdrop) {
    pixman_region32_union(&scene->batch_backdrop_damage, &scene->batch_backdrop_damage, damage);
  }
}

/**
 * Updates the nodes visibility, xwayland restacking, send leave/enter events
 * and damages the screen. The damage region is used to not only damage the
 * screen, but to direct the update logic to only update certain parts of the
 * screen and not the whole thing. If a NULL damage is given, the damage is
 * assumed to be the previous nodes visibility.
 *
 * Currently, the only usage for an explicit damage is for update scenarios where
 * the scene node might be enabled/disabled. If the scene node is disabled, the
 * update logic will ignore the node. This is normally desirable as most update
 * scenarios like updating the color or whatever. However, it's not what we want
 * when disabling the node. Note that reparenting the node could lead to the node
 * being reparented to a disabled super tree.
 */
static void scene_node_damage_update(struct wlr_scene_node* node, pixman_region32_t* damage, bool restacked);
static void scene_node_update_from(struct wlr_scene_node* node, pixman_region32_t* damage, bool restacked) {
  // The blur source note can recompute the node's visibility at its new place, so take where it showed before first.
  pixman_region32_t visible;
  int x, y;
  if (damage == NULL && wlr_scene_node_coords(node, &x, &y)) {
    pixman_region32_init(&visible);
    scene_node_visibility(node, &visible);
    damage = &visible;
  }
  scene_node_note_update(node);
  scene_node_damage_update(node, damage, restacked);
}

static void scene_node_update(struct wlr_scene_node* node, pixman_region32_t* damage) {
  scene_node_update_from(node, damage, false);
}

// scene_node_update without the update observers, for a change of appearance only: no geometry, visibility or
// drawn source that an observer derives state from. `restacked`: the node may have left the backdrop of a blur it is
// above now.
static void scene_node_damage_update(struct wlr_scene_node* node, pixman_region32_t* damage, bool restacked) {
  struct wlr_scene* scene = scene_node_get_root(node);
  struct scene_effects* effects = NULL;

  int x, y;
  if (!wlr_scene_node_coords(node, &x, &y)) {
    // We assume explicit damage on a disabled tree means the node was just
    // disabled.
    if (damage) {
      effects = scene_effects_get(scene, false);
      scene_lights_sync(effects, node);
      scene_node_cleanup_when_disabled(node, scene->restack_xwayland_surfaces, &scene->outputs);

      if (effects != NULL) {
        const int expand = scene_node_drawn_expand(node);
        if (expand > 0) {
          wlr_region_expand(damage, damage, expand);
        }
      }

      const bool backdrop = restacked || scene_damage_is_backdrop(node, damage);
      if (scene->update_batch_depth > 0) {
        pixman_region32_union(&scene->batch_update, &scene->batch_update, damage);
        scene_batch_damage(scene, damage, backdrop);
      } else {
        scene_update_region(scene, damage);
        scene_damage_outputs_from(scene, damage, backdrop);
      }
      pixman_region32_fini(damage);
    }

    return;
  }
  effects = scene_effects_get(scene, false);

  pixman_region32_t visible;
  if (!damage) {
    pixman_region32_init(&visible);
    scene_node_visibility(node, &visible);
    damage = &visible;
  }

  // Preserve old visibility before light updates recalculate it for the moving subtree.
  scene_lights_sync(effects, node);

  pixman_region32_t update_region;
  pixman_region32_init(&update_region);
  pixman_region32_copy(&update_region, damage);
  TRACY_ZONE_START_N("scene_node_bounds");
  scene_node_bounds(node, x, y, &update_region);
  TRACY_ZONE_END;
  if (effects != NULL) {
    const int expand = scene_node_drawn_expand(node);
    if (expand > 0) {
      wlr_region_expand(&update_region, &update_region, expand);
      wlr_region_expand(damage, damage, expand);
    }
  }

  if (scene->update_batch_depth > 0) {
    // The new visibility is not known before the batch end, so the new bounds stand in for it.
    pixman_region32_union(&scene->batch_update, &scene->batch_update, &update_region);
    scene_batch_damage(scene, &update_region, restacked || scene_damage_is_backdrop(node, &update_region));
    pixman_region32_fini(&update_region);
    pixman_region32_fini(damage);
    return;
  }

  scene_update_region(scene, &update_region);
  pixman_region32_fini(&update_region);

  scene_node_visibility(node, damage);
  scene_damage_outputs_from(scene, damage, restacked || scene_damage_is_backdrop(node, damage));
  pixman_region32_fini(damage);
}

void wlr_scene_update_batch_begin(struct wlr_scene* scene) { scene->update_batch_depth++; }

void wlr_scene_update_batch_end(struct wlr_scene* scene) {
  assert(scene->update_batch_depth > 0);
  if (--scene->update_batch_depth == 0) {
    wlr_scene_update_batch_apply(scene);
  }
}

void wlr_scene_update_batch_apply(struct wlr_scene* scene) {
  if (pixman_region32_empty(&scene->batch_update)) {
    return;
  }
  // Recomputing visibility over a larger area is exact, and one box walks faster than a many-rect union.
  pixman_region32_t update_region;
  const struct pixman_box32* extents = pixman_region32_extents(&scene->batch_update);
  pixman_region32_init_rect(
      &update_region, extents->x1, extents->y1, extents->x2 - extents->x1, extents->y2 - extents->y1
  );
  pixman_region32_clear(&scene->batch_update);
  scene_update_region(scene, &update_region);
  pixman_region32_fini(&update_region);
  scene_damage_outputs_from(scene, &scene->batch_damage, false);
  scene_damage_outputs(scene, &scene->batch_backdrop_damage);
  pixman_region32_clear(&scene->batch_damage);
  pixman_region32_clear(&scene->batch_backdrop_damage);
}

// Damages the node's drawn bounds, including any expand margin, on every
// output. Persistent effects change only what they draw. `min_expand` keeps
// a margin the node's slots drew before they changed.
static void scene_effect_damage(struct wlr_scene_node* node, int min_expand) {
  int x, y;
  if (!wlr_scene_node_coords(node, &x, &y)) {
    return;
  }
  pixman_region32_t bounds;
  pixman_region32_init(&bounds);
  scene_node_bounds(node, x, y, &bounds);
  const int expand = scene_node_effect_expand(node);
  const int margin = expand > min_expand ? expand : min_expand;
  if (margin > 0) {
    wlr_region_expand(&bounds, &bounds, margin);
  }
  struct scene_animation* animation = scene_animation_get(node);
  int rx, ry;
  if (animation != NULL && animation->light != NULL && wlr_scene_node_coords(&animation->light->rect->node, &rx, &ry)) {
    const struct wlr_scene_rect* rect = animation->light->rect;
    pixman_region32_union_rect(&bounds, &bounds, rx, ry, rect->width, rect->height);
  }
  if (!pixman_region32_empty(&bounds)) {
    scene_node_note_update(node);
  }
  scene_damage_outputs(scene_node_get_root(node), &bounds);
  pixman_region32_fini(&bounds);
}

static void scene_effect_damage_subtree(struct wlr_scene_node* node) {
  struct scene_animation* animation = scene_animation_get(node);
  if (animation != NULL) {
    scene_effect_damage(node, animation_expand(animation));
  }
  if (node->type != WLR_SCENE_NODE_TREE) {
    return;
  }
  struct wlr_scene_node* child;
  wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
    if (child->enabled) {
      scene_effect_damage_subtree(child);
    }
  }
}

// Damages the drawn bounds and expand margins of every effect on `node` and
// its enabled descendants. A node that is not drawn has nothing to damage.
static void scene_effect_damage_margins(struct wlr_scene_node* node) {
  int x, y;
  // The root goes down with its outputs; nothing is left to damage.
  if (node->parent == NULL
      || scene_effects_get(scene_node_get_root(node), false) == NULL
      || !wlr_scene_node_coords(node, &x, &y)) {
    return;
  }
  scene_effect_damage_subtree(node);
}

static bool uniforms_equal(const struct fx_animation_parameters* a, const struct fx_animation_parameters* b) {
  if (a->uniform_count != b->uniform_count) {
    return false;
  }
  for (unsigned i = 0; i < a->uniform_count && i < FX_UNIFORMS_MAX; i++) {
    const struct fx_uniform* x = &a->uniforms[i];
    const struct fx_uniform* y = &b->uniforms[i];
    if (x->type != y->type || x->count != y->count || strncmp(x->name, y->name, FX_UNIFORM_NAME_MAX) != 0) {
      return false;
    }
    unsigned values = x->count * fx_uniform_components(x->type);
    if (x->type == FX_UNIFORM_INT || x->type == FX_UNIFORM_BOOL) {
      values = values > 4 ? 4 : values;
      if (memcmp(x->ints, y->ints, values * sizeof(x->ints[0])) != 0) {
        return false;
      }
    } else {
      values = values > FX_UNIFORM_FLOATS_MAX ? FX_UNIFORM_FLOATS_MAX : values;
      if (memcmp(x->floats, y->floats, values * sizeof(x->floats[0])) != 0) {
        return false;
      }
    }
  }
  return true;
}

static bool parameters_equal(const struct fx_animation_parameters* a, const struct fx_animation_parameters* b) {
  return a->progress == b->progress
      && a->linear_progress == b->linear_progress
      && a->direction == b->direction
      && a->transition_id == b->transition_id
      && memcmp(a->random_seed, b->random_seed, sizeof(a->random_seed)) == 0
      && a->expand == b->expand
      && a->scale == b->scale
      && a->light.enabled == b->light.enabled
      && a->light.spread == b->light.spread
      && a->light.intensity == b->light.intensity
      && a->light.threshold == b->light.threshold
      && uniforms_equal(a, b);
}

bool wlr_scene_node_set_animation_isolation(struct wlr_scene_node* node, unsigned slot, const void* group) {
  assert(slot < FX_ANIMATION_SLOTS);
  struct scene_animation* animation = scene_animation_get(node);
  if (animation == NULL || animation->shaders[slot] == NULL) {
    return false;
  }
  if (animation->isolation_group != group || animation->isolation_slot != slot) {
    animation->isolation_group = group;
    animation->isolation_slot = slot;
    scene_node_note_update(node);
    scene_node_update(&animation->scene->tree.node, NULL);
  }
  return true;
}

void wlr_scene_node_set_animation(
    struct wlr_scene_node* node, unsigned slot, struct fx_effect_shader* shader,
    const struct fx_animation_parameters* parameters
) {
  assert(slot < FX_ANIMATION_SLOTS);
  struct scene_animation* animation = scene_animation_get(node);
  if (animation == NULL && shader == NULL) {
    return;
  }
  struct wlr_scene* scene = scene_node_get_root(node);
  if (animation == NULL) {
    animation = calloc(1, sizeof(*animation));
    if (animation == NULL) {
      return;
    }
    animation->node = node;
    animation->scene = scene_node_get_root(node);
    for (unsigned i = 0; i < FX_ANIMATION_SLOTS; i++) {
      fx_animation_history_init(&animation->histories[i]);
    }
    struct scene_effects* effects = scene_effects_get(animation->scene, true);
    if (effects == NULL) {
      free(animation);
      return;
    }
    wlr_addon_init(&animation->addon, &node->addons, &scene_animation_impl, &scene_animation_impl);
    wl_list_insert(&effects->animations, &animation->link);
  }
  if (shader == NULL && animation->isolation_slot == slot) {
    animation->isolation_group = NULL;
  }
  struct fx_effect_shader* previous = animation->shaders[slot];
  const bool same_transition = previous != NULL
      && shader != NULL
      && parameters != NULL
      && !fx_slot_persistent(slot)
      && parameters->transition_id == animation->parameters[slot].transition_id;
  // A transient slot restarts when its transition changes; a persistent slot only when its program does
  // (a reload with a new source). Either resets the slot's feedback history.
  const bool restarted =
      previous != NULL && shader != NULL && (fx_slot_persistent(slot) ? previous != shader : !same_transition);
  if (previous != NULL
      && shader != NULL
      && parameters != NULL
      && same_transition
      && previous->renderer == shader->renderer) {
    shader = previous;
  }
  struct fx_animation_parameters next = parameters != NULL ? *parameters : animation->parameters[slot];
  const bool parameters_equal_now = parameters_equal(&next, &animation->parameters[slot]);
  if (previous == shader && !restarted && parameters_equal_now) {
    return;
  }
  // An empty slot changes nothing drawn; keep its parameters for a later bind's restart test.
  if (previous == NULL && shader == NULL) {
    animation->parameters[slot] = next;
    return;
  }
  // Transient slots update the scene root below. Preserve the changed subtree
  // identity for callers tracking only a background layer.
  scene_node_note_update(node);
  if (previous != shader || restarted) {
    fx_animation_history_reset(&animation->histories[slot]);
  }
  const int previous_expand = animation_expand(animation);
  animation->shaders[slot] = fx_effect_shader_ref(shader);
  fx_effect_shader_unref(previous);
  if (parameters != NULL || shader != NULL) {
    animation->parameters[slot] = next;
  }
  bool populated = false;
  for (unsigned i = 0; i < FX_ANIMATION_SLOTS; i++) {
    populated |= animation->shaders[i] != NULL;
  }
  const bool was_transient = animation->transient;
  const bool was_persistent = animation->persistent;
  const bool was_bounded = animation->bounded;
  scene_animation_classify(animation);
  const bool presence_changed = previous == NULL
      || shader == NULL
      || was_transient != animation->transient
      || was_persistent != animation->persistent
      || was_bounded != animation->bounded;
  const bool transient_now = animation->transient;
  struct scene_effects* effects = scene_effects_get(animation->scene, false);
  if (effects != NULL) {
    scene_effects_recount(effects);
  }
  if (populated && (animation->shaders[FX_SLOT_BORDER_EFFECT] != NULL || animation->light != NULL)) {
    scene_light_sync(effects, animation);
  }
  if (!populated) {
    scene_effect_damage(node, previous_expand);
    scene_animation_destroy(&animation->addon);
    if (!was_transient) {
      scene_node_update(node, NULL);
    } else {
      scene_node_update(&scene->tree.node, NULL);
    }
    return;
  }
  if (transient_now || was_transient) {
    // Progress can change arbitrary texels, so damage the complete scene while custom effects run.
    // Bounded slots fall through: their program only reads and writes texels inside the node.
    scene_node_update(&scene->tree.node, NULL);
  } else if (presence_changed) {
    scene_effect_damage(node, previous_expand);
    scene_node_update(node, NULL);
  } else {
    scene_effect_damage(node, previous_expand);
  }
}

void wlr_scene_node_clear_animations(struct wlr_scene_node* node) {
  struct scene_animation* animation = scene_animation_get(node);
  if (animation != NULL) {
    scene_node_note_update(node);
    const bool transient = animation->transient;
    if (!transient) {
      scene_effect_damage(node, 0);
    }
    scene_animation_destroy(&animation->addon);
    if (transient) {
      scene_node_update(&scene_node_get_root(node)->tree.node, NULL);
    } else {
      scene_node_update(node, NULL);
    }
  }
}

bool wlr_scene_node_set_animation_output_clip(struct wlr_scene_node* node, const struct wlr_box* box) {
  struct scene_animation* animation = scene_animation_get(node);
  if (animation == NULL) {
    return false;
  }
  const bool clear = box == NULL;
  if ((clear && !animation->output_clip_enabled)
      || (!clear && animation->output_clip_enabled && wlr_box_equal(&animation->output_clip, box))) {
    return true;
  }
  scene_node_note_update(node);
  struct wlr_scene* scene = scene_node_get_root(node);
  if (clear) {
    animation->output_clip_enabled = false;
    animation->output_clip = (struct wlr_box){0};
  } else {
    animation->output_clip_enabled = true;
    animation->output_clip = *box;
  }
  // Animation effects can sample or produce any texel inside their canvas.
  // Rebuild complete coverage for both the old and new output clip.
  scene_node_update(&scene->tree.node, NULL);
  return true;
}

void wlr_scene_node_copy_animations_for_snapshot(struct wlr_scene_node* destination, struct wlr_scene_node* source) {
  struct scene_animation* animation = scene_animation_get(source);
  if (animation == NULL) {
    return;
  }
  for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
    if (animation->shaders[slot] != NULL) {
      // Outer lifecycle slots (closing and above) become the opening slot; every other slot keeps its index.
      const unsigned destination_slot = slot >= FX_SLOT_WINDOWS_OUT ? FX_SLOT_WINDOWS_IN : slot;
      struct fx_animation_parameters frozen = animation->parameters[slot];
      frozen.light.enabled = false;
      wlr_scene_node_set_animation(destination, destination_slot, animation->shaders[slot], &frozen);
      struct scene_animation* copy = scene_animation_get(destination);
      if (copy != NULL) {
        copy->parameters[destination_slot] = frozen;
        fx_animation_history_move(&copy->histories[destination_slot], &animation->histories[slot]);
      }
    }
  }
}

struct fx_effect_requirements wlr_scene_node_effect_requirements(struct wlr_scene_node* node) {
  struct fx_effect_requirements requirements = {0};
  struct scene_animation* animation = scene_animation_get(node);
  if (animation != NULL) {
    requirements.persistent = animation->persistent;
    requirements.in_place = animation->in_place;
    requirements.light =
        animation->shaders[FX_SLOT_BORDER_EFFECT] != NULL && animation->parameters[FX_SLOT_BORDER_EFFECT].light.enabled;
  }
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
      const struct fx_effect_requirements nested = wlr_scene_node_effect_requirements(child);
      requirements.persistent |= nested.persistent;
      requirements.in_place |= nested.in_place;
      requirements.light |= nested.light;
    }
  }
  return requirements;
}

void wlr_scene_tree_set_clip(struct wlr_scene_tree* tree, const struct wlr_box* box) {
  struct wlr_box new_clip = box != NULL ? *box : (struct wlr_box){0};
  struct scene_tree_clip* clip = scene_tree_clip_try_get(tree);

  if (wlr_box_empty(&new_clip)) {
    if (clip == NULL) {
      return;
    }
    scene_tree_clip_addon_destroy(&clip->addon);
    tree->node.tree_clipped = false;
  } else if (clip != NULL) {
    if (wlr_box_equal(&clip->box, &new_clip)) {
      return;
    }
    clip->box = new_clip;
  } else {
    clip = calloc(1, sizeof(*clip));
    if (clip == NULL) {
      wlr_log(WLR_ERROR, "Failed to allocate scene tree clip");
      return;
    }
    clip->box = new_clip;
    wlr_addon_init(&clip->addon, &tree->node.addons, &scene_tree_clip_addon_impl, &scene_tree_clip_addon_impl);
    tree->node.tree_clipped = true;
  }

  scene_node_update(&tree->node, NULL);
}

bool wlr_scene_node_set_clip_region(struct wlr_scene_node* node, const pixman_region32_t* region) {
  struct scene_node_clip* clip = scene_node_clip_try_get(node);
  if (region == NULL) {
    if (clip == NULL) {
      return true;
    }
    scene_node_clip_addon_destroy(&clip->addon);
    node->region_clipped = false;
  } else {
    if (clip != NULL && pixman_region32_equal(&clip->region, region)) {
      return true;
    }
    pixman_region32_t copy;
    pixman_region32_init(&copy);
    if (!pixman_region32_copy(&copy, region)) {
      pixman_region32_fini(&copy);
      return false;
    }
    if (clip == NULL) {
      clip = calloc(1, sizeof(*clip));
      if (clip == NULL) {
        pixman_region32_fini(&copy);
        return false;
      }
      pixman_region32_init(&clip->region);
      wlr_addon_init(&clip->addon, &node->addons, &scene_node_clip_addon_impl, &scene_node_clip_addon_impl);
      node->region_clipped = true;
    }
    pixman_region32_fini(&clip->region);
    clip->region = copy;
  }
  scene_node_update(node, NULL);
  return true;
}

const pixman_region32_t* wlr_scene_node_get_clip_region(const struct wlr_scene_node* node) {
  struct scene_node_clip* clip = scene_node_clip_try_get(node);
  return clip != NULL ? &clip->region : NULL;
}

struct wlr_scene_rect*
wlr_scene_rect_create(struct wlr_scene_tree* parent, int width, int height, const float color[static 4]) {
  assert(parent);
  assert(width >= 0 && height >= 0);

  struct wlr_scene_rect* scene_rect = calloc(1, sizeof(*scene_rect));
  if (scene_rect == NULL) {
    return NULL;
  }
  scene_node_init(&scene_rect->node, WLR_SCENE_NODE_RECT, parent);

  scene_rect->width = width;
  scene_rect->height = height;
  memcpy(scene_rect->color, color, sizeof(scene_rect->color));
  scene_rect->corners = (struct fx_corner_radii){0};
  scene_rect->accepts_input = true;
  scene_rect->clipped_region = clipped_region_get_default();

  scene_node_update(&scene_rect->node, NULL);

  return scene_rect;
}

void wlr_scene_rect_set_size(struct wlr_scene_rect* rect, int width, int height) {
  if (rect->width == width && rect->height == height) {
    return;
  }

  assert(width >= 0 && height >= 0);

  rect->width = width;
  rect->height = height;
  scene_node_update(&rect->node, NULL);
}

void wlr_scene_rect_set_color(struct wlr_scene_rect* rect, const float color[static 4]) {
  if (memcmp(rect->color, color, sizeof(rect->color)) == 0) {
    return;
  }

  memcpy(rect->color, color, sizeof(rect->color));
  scene_node_update(&rect->node, NULL);
}

struct wlr_scene_border* wlr_scene_border_create(
    struct wlr_scene_tree* parent, const float inner_color[static 4], const float outer_color[static 4]
) {
  assert(parent);

  struct wlr_scene_border* border = calloc(1, sizeof(*border));
  if (border == NULL) {
    return NULL;
  }
  scene_node_init(&border->node, WLR_SCENE_NODE_BORDER, parent);
  memcpy(border->inner_color, inner_color, sizeof(border->inner_color));
  memcpy(border->outer_color, outer_color, sizeof(border->outer_color));
  border->clipped_region = clipped_region_get_default();
  scene_node_update(&border->node, NULL);
  return border;
}

void wlr_scene_border_set_geometry(
    struct wlr_scene_border* border, int width, int height, int inner_width, int outer_width,
    struct clipped_region clipped_region, struct fx_corner_radii seam_corners, struct fx_corner_radii outer_corners
) {
  assert(width >= 0 && height >= 0);
  assert(inner_width >= 0 && outer_width >= 0);
  if (border->width == width
      && border->height == height
      && border->inner_width == inner_width
      && border->outer_width == outer_width
      && fx_corner_radii_eq(border->clipped_region.corners, clipped_region.corners)
      && fx_corner_radii_eq(border->seam_corners, seam_corners)
      && fx_corner_radii_eq(border->outer_corners, outer_corners)
      && wlr_box_equal(&border->clipped_region.area, &clipped_region.area)) {
    return;
  }

  border->width = width;
  border->height = height;
  border->inner_width = inner_width;
  border->outer_width = outer_width;
  border->clipped_region = clipped_region;
  border->seam_corners = seam_corners;
  border->outer_corners = outer_corners;
  scene_node_update(&border->node, NULL);
}

// A color change keeps geometry and visibility (a border is never opaque), so only the ring's visible pixels need
// damage: the node box minus its hole, without the hole's rounded corner squares. The hole is the window content.
static void scene_border_damage_ring(struct wlr_scene_border* border) {
  struct wlr_scene_node* node = &border->node;
  struct wlr_scene* scene = scene_node_get_root(node);
  int x, y;
  if (!wlr_scene_node_coords(node, &x, &y)) {
    return;
  }
  // An effect margin draws past the ring into the hole; keep the full update for it.
  if (scene_effects_get(scene, false) != NULL && scene_node_drawn_expand(node) > 0) {
    scene_node_update(node, NULL);
    return;
  }
  scene_node_note_update(node);
  pixman_region32_t damage;
  pixman_region32_init(&damage);
  pixman_region32_copy(&damage, &node->visible);
  const struct wlr_box* hole = &border->clipped_region.area;
  const struct fx_corner_radii* c = &border->clipped_region.corners;
  int r = c->top_left;
  r = c->top_right > r ? c->top_right : r;
  r = c->bottom_right > r ? c->bottom_right : r;
  r = c->bottom_left > r ? c->bottom_left : r;
  if (!wlr_box_empty(hole) && hole->width > 2 * r && hole->height > 2 * r) {
    pixman_region32_t inner;
    pixman_region32_init_rect(&inner, x + hole->x, y + hole->y + r, hole->width, hole->height - 2 * r);
    pixman_region32_union_rect(&inner, &inner, x + hole->x + r, y + hole->y, hole->width - 2 * r, hole->height);
    pixman_region32_subtract(&damage, &damage, &inner);
    pixman_region32_fini(&inner);
  }
  scene_damage_outputs(scene, &damage);
  pixman_region32_fini(&damage);
}

void wlr_scene_border_set_colors(
    struct wlr_scene_border* border, const float inner_color[static 4], const float outer_color[static 4]
) {
  if (memcmp(border->inner_color, inner_color, sizeof(border->inner_color)) == 0
      && memcmp(border->outer_color, outer_color, sizeof(border->outer_color)) == 0) {
    return;
  }

  memcpy(border->inner_color, inner_color, sizeof(border->inner_color));
  memcpy(border->outer_color, outer_color, sizeof(border->outer_color));
  scene_border_damage_ring(border);
}

static void scene_buffer_handle_buffer_release(struct wl_listener* listener, void* data) {
  struct wlr_scene_buffer* scene_buffer = wl_container_of(listener, scene_buffer, buffer_release);

  scene_buffer->buffer = NULL;
  wl_list_remove(&scene_buffer->buffer_release.link);
  wl_list_init(&scene_buffer->buffer_release.link);
}

static void scene_buffer_mark_mirror_lock(struct wlr_scene_buffer* scene_buffer, bool locked) {
  struct wlr_client_buffer* client = scene_buffer->mirror && scene_buffer->own_buffer && scene_buffer->buffer != NULL
                                         ? wlr_client_buffer_get(scene_buffer->buffer)
                                         : NULL;
  if (client == NULL) {
    return;
  }
  if (locked) {
    client->n_ignore_locks++;
  } else if (client->n_ignore_locks > 0) {
    client->n_ignore_locks--;
  }
}

void wlr_scene_buffer_set_mirror(struct wlr_scene_buffer* scene_buffer, bool mirror) {
  if (scene_buffer->mirror == mirror) {
    return;
  }
  scene_buffer_mark_mirror_lock(scene_buffer, false);
  scene_buffer->mirror = mirror;
  scene_buffer_mark_mirror_lock(scene_buffer, true);
}

static void scene_buffer_set_buffer(struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer) {
  wl_list_remove(&scene_buffer->buffer_release.link);
  wl_list_init(&scene_buffer->buffer_release.link);
  if (scene_buffer->own_buffer) {
    scene_buffer_mark_mirror_lock(scene_buffer, false);
    wlr_buffer_unlock(scene_buffer->buffer);
  }
  scene_buffer->buffer = NULL;
  scene_buffer->own_buffer = false;
  scene_buffer->buffer_width = scene_buffer->buffer_height = 0;
  scene_buffer->buffer_is_opaque = false;

  if (!buffer) {
    return;
  }

  scene_buffer->own_buffer = true;
  scene_buffer->buffer = wlr_buffer_lock(buffer);
  scene_buffer_mark_mirror_lock(scene_buffer, true);
  scene_buffer->buffer_width = buffer->width;
  scene_buffer->buffer_height = buffer->height;
  scene_buffer->buffer_is_opaque = wlr_buffer_is_opaque(buffer);

  scene_buffer->buffer_release.notify = scene_buffer_handle_buffer_release;
  wl_signal_add(&buffer->events.release, &scene_buffer->buffer_release);
}

static void scene_buffer_handle_renderer_destroy(struct wl_listener* listener, void* data) {
  struct wlr_scene_buffer* scene_buffer = wl_container_of(listener, scene_buffer, renderer_destroy);
  scene_buffer_set_texture(scene_buffer, NULL);
}

static void scene_buffer_set_texture(struct wlr_scene_buffer* scene_buffer, struct wlr_texture* texture) {
  wl_list_remove(&scene_buffer->renderer_destroy.link);
  wlr_texture_destroy(scene_buffer->texture);
  scene_buffer->texture = texture;

  if (texture != NULL) {
    scene_buffer->renderer_destroy.notify = scene_buffer_handle_renderer_destroy;
    wl_signal_add(&texture->renderer->events.destroy, &scene_buffer->renderer_destroy);
  } else {
    wl_list_init(&scene_buffer->renderer_destroy.link);
  }
}

static void scene_buffer_set_wait_timeline(
    struct wlr_scene_buffer* scene_buffer, struct wlr_drm_syncobj_timeline* timeline, uint64_t point
) {
  wlr_drm_syncobj_timeline_unref(scene_buffer->wait_timeline);
  if (timeline != NULL) {
    scene_buffer->wait_timeline = wlr_drm_syncobj_timeline_ref(timeline);
    scene_buffer->wait_point = point;
  } else {
    scene_buffer->wait_timeline = NULL;
    scene_buffer->wait_point = 0;
  }
}

inline void wlr_scene_rect_set_corner_radius(struct wlr_scene_rect* rect, int corner_radius) {
  wlr_scene_rect_set_corner_radii(rect, corner_radii_all(corner_radius));
}

void wlr_scene_rect_set_corner_radii(struct wlr_scene_rect* rect, struct fx_corner_radii corners) {
  if (fx_corner_radii_eq(rect->corners, corners)) {
    return;
  }

  rect->corners = corners;
  scene_node_update(&rect->node, NULL);
}

void wlr_scene_rect_set_skip_when_covered(struct wlr_scene_rect* rect, bool skip) {
  if (rect->skip_when_covered == skip) {
    return;
  }
  rect->skip_when_covered = skip;
  scene_node_update(&rect->node, NULL);
}

void wlr_scene_rect_set_ring(struct wlr_scene_rect* rect, int pixels) {
  if (rect->ring == pixels) {
    return;
  }
  rect->ring = pixels;
  scene_node_update(&rect->node, NULL);
}

void wlr_scene_rect_set_fade(struct wlr_scene_rect* rect, float fade) {
  if (rect->fade == fade) {
    return;
  }
  rect->fade = fade;
  scene_node_update(&rect->node, NULL);
}

void wlr_scene_rect_set_clipped_region(struct wlr_scene_rect* rect, struct clipped_region clipped_region) {
  if (fx_corner_radii_eq(rect->clipped_region.corners, clipped_region.corners)
      && wlr_box_equal(&rect->clipped_region.area, &clipped_region.area)) {
    return;
  }

  rect->clipped_region = clipped_region;
  scene_node_update(&rect->node, NULL);
}

struct wlr_scene_shadow* wlr_scene_shadow_create(
    struct wlr_scene_tree* parent, int width, int height, int corner_radius, float blur_sigma,
    const float color[static 4]
) {
  struct wlr_scene_shadow* scene_shadow = calloc(1, sizeof(*scene_shadow));
  if (scene_shadow == NULL) {
    return NULL;
  }
  assert(parent);
  scene_node_init(&scene_shadow->node, WLR_SCENE_NODE_SHADOW, parent);

  scene_shadow->width = width;
  scene_shadow->height = height;
  scene_shadow->corner_radius = corner_radius;
  scene_shadow->blur_sigma = blur_sigma;
  memcpy(scene_shadow->color, color, sizeof(scene_shadow->color));
  scene_shadow->clipped_region = clipped_region_get_default();

  scene_node_update(&scene_shadow->node, NULL);

  return scene_shadow;
}

void wlr_scene_shadow_set_size(struct wlr_scene_shadow* shadow, int width, int height) {
  if (shadow->width == width && shadow->height == height) {
    return;
  }

  shadow->width = width;
  shadow->height = height;
  scene_node_update(&shadow->node, NULL);
}

void wlr_scene_shadow_set_corner_radius(struct wlr_scene_shadow* shadow, int corner_radius) {
  if (shadow->corner_radius == corner_radius) {
    return;
  }

  shadow->corner_radius = corner_radius;
  scene_node_update(&shadow->node, NULL);
}

void wlr_scene_shadow_set_blur_sigma(struct wlr_scene_shadow* shadow, float blur_sigma) {
  if (shadow->blur_sigma == blur_sigma) {
    return;
  }

  shadow->blur_sigma = blur_sigma;
  scene_node_update(&shadow->node, NULL);
}

void wlr_scene_shadow_set_color(struct wlr_scene_shadow* shadow, const float color[static 4]) {
  if (memcmp(shadow->color, color, sizeof(shadow->color)) == 0) {
    return;
  }

  memcpy(shadow->color, color, sizeof(shadow->color));
  scene_node_update(&shadow->node, NULL);
}

void wlr_scene_shadow_set_clipped_region(struct wlr_scene_shadow* shadow, struct clipped_region clipped_region) {
  if (fx_corner_radii_eq(shadow->clipped_region.corners, clipped_region.corners)
      && wlr_box_equal(&shadow->clipped_region.area, &clipped_region.area)) {
    return;
  }

  shadow->clipped_region = clipped_region;
  scene_node_update(&shadow->node, NULL);
}

static void scene_output_dirty_optimized_blur(struct wlr_scene_output* output, struct wlr_scene_node* node);

static void mark_all_optimized_blur_nodes_dirty(struct wlr_scene_node* node) {
  if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
    struct wlr_scene_optimized_blur* scene_blur = wlr_scene_optimized_blur_from_node(node);
    wlr_scene_optimized_blur_mark_dirty(scene_blur);
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) { mark_all_optimized_blur_nodes_dirty(child); }
  }
}

struct wlr_scene_blur* wlr_scene_blur_create(struct wlr_scene_tree* parent, int width, int height) {
  struct wlr_scene_blur* blur = calloc(1, sizeof(*blur));
  if (blur == NULL) {
    return NULL;
  }
  assert(parent);
  scene_node_init(&blur->node, WLR_SCENE_NODE_BLUR, parent);
  pixman_region32_init(&blur->uncovered);

  blur->alpha = 1.0f;
  blur->ignore_alpha = 0.0f;
  blur->strength = 1.0f;
  blur->content_scale = 1.0f;
  blur->clipped_region = (struct clipped_region){0};
  blur->corners = corner_radii_all(0);
  blur->should_only_blur_bottom_layer = false;
  blur->adaptive = false;
  blur->use_cache = false;
  blur->cached_outputs = UINT64_MAX;
  blur->transparency_mask_source = linked_node_init();
  blur->front_source = linked_node_init();
  blur->width = width;
  blur->height = height;

  scene_node_update(&blur->node, NULL);

  return blur;
}

void wlr_scene_blur_set_size(struct wlr_scene_blur* blur, int width, int height) {
  if (blur->width == width && blur->height == height) {
    return;
  }

  blur->width = width;
  blur->height = height;

  scene_node_update(&blur->node, NULL);
}

inline void wlr_scene_blur_set_corner_radius(struct wlr_scene_blur* blur, int corner_radius) {
  wlr_scene_blur_set_corner_radii(blur, corner_radii_all(corner_radius));
}

// The scene reaches its renderers through its outputs; without one the programs link on their first draw.
static void scene_blur_warm_glass(struct wlr_scene_blur* blur, enum fx_glass_variant variant) {
  struct wlr_scene_output* output;
  wl_list_for_each(output, &scene_node_get_root(&blur->node)->outputs, link) {
    if (output->output->renderer != NULL) {
      fx_renderer_warm_glass_part(output->output->renderer, variant);
    }
  }
}

// Queues only the window-glass variants this node and scene/output configuration can draw with.
static void scene_blur_warm_window_glass(struct wlr_scene_blur* blur) {
  int x, y;
  if (blur->glass.on || !wlr_scene_node_coords(&blur->node, &x, &y)) {
    return;
  }
  if (!fx_is_window_glass(blur->liquid, blur->rim, blur->liquid_merge.count, blur->liquid_rotation)) {
    return;
  }
  struct wlr_scene* scene = scene_node_get_root(&blur->node);
  const struct blur_data applied = blur_data_apply_strength(&scene->blur_data, blur->strength);
  const bool effects = blur_data_should_parameters_blur_effects(&applied);
  const bool flares = blur->corners.top_left < 0 || blur->corners.top_right < 0
      || blur->corners.bottom_left < 0 || blur->corners.bottom_right < 0;
  const bool optimized = blur->should_only_blur_bottom_layer || blur->adaptive;
  const bool live = !blur->should_only_blur_bottom_layer || blur->adaptive;
  const bool sharp = !is_scene_blur_enabled(&applied);
  struct wlr_scene_output* output;
  wl_list_for_each(output, &scene->outputs, link) {
    if (output->output == NULL || output->output->renderer == NULL) {
      continue;
    }
    const uint32_t output_format =
        output->output->swapchain != NULL ? output->output->swapchain->format.format : 0;
    const bool has_color_transform =
        output->combined_color_transform != NULL || output->output->image_description != NULL;
    fx_renderer_warm_window_glass(
        output->output->renderer, output_format, has_color_transform, effects, flares, optimized, live, sharp
    );
  }
}

static void scene_node_warm_window_glass(struct wlr_scene_node* node) {
  if (!node->enabled) {
    return;
  }
  if (node->type == WLR_SCENE_NODE_BLUR) {
    scene_blur_warm_window_glass(wlr_scene_blur_from_node(node));
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &tree->children, link) { scene_node_warm_window_glass(child); }
  }
}

void wlr_scene_blur_set_corner_radii(struct wlr_scene_blur* blur, struct fx_corner_radii corners) {
  if (fx_corner_radii_eq(blur->corners, corners)) {
    return;
  }

  blur->corners = corners;
  if (corners.top_left < 0 || corners.top_right < 0 || corners.bottom_left < 0 || corners.bottom_right < 0) {
    scene_blur_warm_window_glass(blur);
  }
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_flare_across(struct wlr_scene_blur* blur, bool across) {
  if (blur->flare_across == across) {
    return;
  }
  blur->flare_across = across;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_should_only_blur_bottom_layer(struct wlr_scene_blur* blur, bool should_only_blur_bottom_layer) {
  if (blur->should_only_blur_bottom_layer == should_only_blur_bottom_layer) {
    return;
  }

  blur->should_only_blur_bottom_layer = should_only_blur_bottom_layer;
  scene_blur_warm_window_glass(blur);
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_adaptive(struct wlr_scene_blur* blur, bool adaptive) {
  if (blur->adaptive == adaptive) {
    return;
  }

  blur->adaptive = adaptive;
  blur->use_cache = false;
  blur->cached_outputs = UINT64_MAX;
  scene_blur_warm_window_glass(blur);
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_transparency_mask_source(struct wlr_scene_blur* blur, struct wlr_scene_buffer* source) {
  if (source == NULL && blur->transparency_mask_source.link == NULL) {
    return;
  }

  if (source != NULL && linked_nodes_are_linked(&blur->transparency_mask_source, &source->blur)) {
    return;
  }

  linked_node_destroy(&blur->transparency_mask_source);
  linked_node_destroy(&source->blur);

  if (source != NULL) {
    linked_node_init_link(&blur->transparency_mask_source, &source->blur);
  }

  scene_node_update(&blur->node, NULL);
}

struct wlr_scene_buffer* wlr_scene_blur_get_transparency_mask_source(struct wlr_scene_blur* blur) {
  struct linked_node* node = linked_nodes_get_sibling(&blur->transparency_mask_source);
  if (node == NULL) {
    return NULL;
  }

  struct wlr_scene_buffer* output = wl_container_of(node, output, blur);
  return output;
}

static struct wlr_scene_buffer* scene_blur_get_front(struct wlr_scene_blur* blur) {
  struct linked_node* node = linked_nodes_get_sibling(&blur->front_source);
  if (node == NULL) {
    return NULL;
  }

  struct wlr_scene_buffer* output = wl_container_of(node, output, blur);
  return output;
}

void wlr_scene_blur_set_front(struct wlr_scene_blur* blur, struct wlr_scene_buffer* source, float strength) {
  const bool same = source != NULL ? linked_nodes_are_linked(&blur->front_source, &source->blur)
                                   : blur->front_source.link == NULL;
  if (same && blur->front_strength == strength) {
    return;
  }

  if (!same) {
    linked_node_destroy(&blur->front_source);
    if (source != NULL) {
      linked_node_destroy(&source->blur);
      linked_node_init_link(&blur->front_source, &source->blur);
    }
  }
  blur->front_strength = strength;
  if (source != NULL) {
    scene_blur_warm_glass(blur, FX_GLASS_SHAPED);
  }

  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_alpha(struct wlr_scene_blur* blur, float alpha) {
  if (blur->alpha == alpha) {
    return;
  }

  blur->alpha = alpha;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_liquid_merge(struct wlr_scene_blur* blur, const struct wlr_scene_blur_merge* merge) {
  struct wlr_scene_blur_merge next = {0};
  if (merge != NULL && merge->count >= 2) {
    next = *merge;
    if (next.count > FX_LIQUID_MERGE_MAX) {
      next.count = FX_LIQUID_MERGE_MAX;
    }
  }
  if (memcmp(&next, &blur->liquid_merge, sizeof(next)) == 0) {
    return;
  }
  blur->liquid_merge = next;
  if (next.count >= 2) {
    scene_blur_warm_window_glass(blur);
  }
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_liquid_shape(struct wlr_scene_blur* blur, const struct wlr_box* box, int radius) {
  const struct wlr_box next = box != NULL ? *box : (struct wlr_box){0};
  if (wlr_box_equal(&blur->liquid_box, &next) && blur->liquid_exact.width == 0.0 && blur->liquid_radius == (float)radius) {
    return;
  }
  blur->liquid_box = next;
  blur->liquid_exact = (struct wlr_fbox){0};
  blur->liquid_radius = (float)radius;
  blur->liquid_rotation = 0.0f;
  scene_node_update(&blur->node, NULL);
}

struct wlr_box wlr_scene_exact_shape_bounds(const struct wlr_fbox* box, double rotation) {
  // 1/256 logical px: below a hundredth of a device pixel at scale 2, above the error of a scaled sum.
  const double slack = 1.0 / 256.0;
  const double c = fabs(cos(rotation));
  const double s = fabs(sin(rotation));
  const double cx = box->x + box->width * 0.5;
  const double cy = box->y + box->height * 0.5;
  const double hw = (c * box->width + s * box->height) * 0.5;
  const double hh = (s * box->width + c * box->height) * 0.5;
  const int x1 = (int)floor(cx - hw + slack);
  const int y1 = (int)floor(cy - hh + slack);
  return (struct wlr_box){
      .x = x1,
      .y = y1,
      .width = (int)ceil(cx + hw - slack) - x1,
      .height = (int)ceil(cy + hh - slack) - y1,
  };
}

void wlr_scene_blur_set_liquid_shape_exact(
    struct wlr_scene_blur* blur, const struct wlr_fbox* box, float radius, float rotation
) {
  if (box == NULL || box->width <= 0.0 || box->height <= 0.0) {
    wlr_scene_blur_set_liquid_shape(blur, NULL, 0);
    return;
  }
  if (wlr_fbox_equal(&blur->liquid_exact, box) && blur->liquid_radius == radius && blur->liquid_rotation == rotation) {
    return;
  }
  // The whole pixels that hold the (rotated) shape bound its damage and its draw.
  blur->liquid_box = wlr_scene_exact_shape_bounds(box, rotation);
  blur->liquid_exact = *box;
  blur->liquid_radius = radius;
  blur->liquid_rotation = rotation;
  if (rotation != 0.0f) {
    scene_blur_warm_window_glass(blur);
  }
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_liquid(struct wlr_scene_blur* blur, float liquid) {
  if (blur->liquid == liquid) {
    return;
  }

  blur->liquid = liquid;
  if (liquid > 0.0f) {
    scene_blur_warm_window_glass(blur);
  }
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_lens(struct wlr_scene_blur* blur, float lens) {
  if (blur->lens == lens) {
    return;
  }
  blur->lens = lens;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_fade_from_source(struct wlr_scene_blur* blur, bool fade_from_source) {
  if (blur->fade_from_source == fade_from_source) {
    return;
  }
  blur->fade_from_source = fade_from_source;
  scene_node_update(&blur->node, NULL);
}

static bool glass_equal(const struct fx_glass* a, const struct fx_glass* b) {
  return a->on == b->on && a->ink == b->ink && a->appear == b->appear && a->bezel == b->bezel && a->bend == b->bend
      && a->rim == b->rim && a->shadow == b->shadow && a->blur == b->blur && memcmp(a->white, b->white, sizeof(a->white)) == 0
      && memcmp(a->black, b->black, sizeof(a->black)) == 0;
}

void wlr_scene_blur_set_glass(struct wlr_scene_blur* blur, const struct fx_glass* glass) {
  if (glass_equal(&blur->glass, glass)) {
    return;
  }
  blur->glass = *glass;
  if (!glass->on) {
    scene_blur_warm_window_glass(blur);
  }
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_tint_mix(struct wlr_scene_blur* blur, const float rgb[3], float amount) {
  if (blur->tint_mix[0] == rgb[0] && blur->tint_mix[1] == rgb[1] && blur->tint_mix[2] == rgb[2]
      && blur->tint_mix[3] == amount) {
    return;
  }
  blur->tint_mix[0] = rgb[0];
  blur->tint_mix[1] = rgb[1];
  blur->tint_mix[2] = rgb[2];
  blur->tint_mix[3] = amount;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_content_scale(struct wlr_scene_blur* blur, float scale) {
  if (blur->content_scale == scale) {
    return;
  }
  blur->content_scale = scale;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_rim(struct wlr_scene_blur* blur, float rim) {
  if (blur->rim == rim) {
    return;
  }

  blur->rim = rim;
  if (rim > 0.0f) {
    scene_blur_warm_window_glass(blur);
  }
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_backdrop_sampling(struct wlr_scene_blur* blur, bool enabled) {
  if (blur->backdrop_sampling == enabled) {
    return;
  }
  blur->backdrop_sampling = enabled;
  if (!enabled) {
    fx_backdrop_probe_destroy(blur->backdrop_probe);
    blur->backdrop_probe = NULL;
  } else {
    // Sample the current backdrop at once rather than on the next unrelated damage.
    scene_node_update(&blur->node, NULL);
  }
}

bool wlr_scene_blur_poll_backdrop(struct wlr_scene_blur* blur, struct fx_backdrop_luminance* luminance) {
  if (fx_backdrop_probe_take_redraw(blur->backdrop_probe)) {
    scene_node_update(&blur->node, NULL);
  }
  return blur->backdrop_probe != NULL && fx_backdrop_probe_poll(blur->backdrop_probe, luminance);
}

void wlr_scene_blur_set_probe_only(struct wlr_scene_blur* blur, bool probe_only) {
  if (blur->probe_only == probe_only) {
    return;
  }
  blur->probe_only = probe_only;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_probe_long(struct wlr_scene_blur* blur, bool probe_long) {
  if (blur->probe_long == probe_long) {
    return;
  }
  blur->probe_long = probe_long;
  fx_backdrop_probe_set_long(blur->backdrop_probe, probe_long);
  scene_node_update(&blur->node, NULL);
}

int wlr_scene_blur_backdrop_poll_ms(const struct wlr_scene_blur* blur) {
  return fx_backdrop_probe_poll_ms(blur->backdrop_probe);
}

void wlr_scene_blur_set_ignore_alpha(struct wlr_scene_blur* blur, float ignore_alpha) {
  if (blur->ignore_alpha == ignore_alpha) {
    return;
  }

  blur->ignore_alpha = ignore_alpha;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_shape(struct wlr_scene_blur* blur, float spread, float thickness) {
  if (blur->shape_spread == spread && blur->shape_thickness == thickness) {
    return;
  }

  blur->shape_spread = spread;
  blur->shape_thickness = thickness;
  if (spread > 0.0f) {
    scene_blur_warm_glass(blur, FX_GLASS_SHAPED);
  }
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_strength(struct wlr_scene_blur* blur, float strength) {
  if (blur->strength == strength) {
    return;
  }

  blur->strength = strength;
  scene_blur_warm_window_glass(blur);
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_full_strength(struct wlr_scene_blur* blur, float full_strength) {
  if (blur->full_strength == full_strength) {
    return;
  }

  blur->full_strength = full_strength;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_clipped_region(struct wlr_scene_blur* blur, struct clipped_region clipped_region) {
  if (fx_corner_radii_eq(blur->clipped_region.corners, clipped_region.corners)
      && wlr_box_equal(&blur->clipped_region.area, &clipped_region.area)) {
    return;
  }

  blur->clipped_region = clipped_region;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_set_background_color(struct wlr_scene* scene, const float color[static 4]) {
  if (memcmp(scene->background_color, color, sizeof(scene->background_color)) == 0) {
    return;
  }

  memcpy(scene->background_color, color, sizeof(scene->background_color));

  // The color decides both what the clear paints and which rects leave the
  // render list, so every output's whole surface is stale.
  struct wlr_scene_output* scene_output;
  wl_list_for_each(scene_output, &scene->outputs, link) { scene_output_damage_whole(scene_output); }
  // The cache renders over the clear colour.
  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
}

void wlr_scene_set_blur_data(
    struct wlr_scene* scene, int num_passes, int radius, float noise, float brightness, float contrast, float saturation
) {
  struct blur_data* buff_data = &scene->blur_data;
  if (buff_data->num_passes == num_passes
      && buff_data->radius == radius
      && buff_data->noise == noise
      && buff_data->brightness == brightness
      && buff_data->contrast == contrast
      && buff_data->saturation == saturation) {
    return;
  }

  buff_data->num_passes = num_passes;
  buff_data->radius = radius;
  buff_data->noise = noise;
  buff_data->brightness = brightness;
  buff_data->contrast = contrast;
  buff_data->saturation = saturation;

  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
  scene_node_update(&scene->tree.node, NULL);
}

void wlr_scene_set_blur_num_passes(struct wlr_scene* scene, int num_passes) {
  struct blur_data* buff_data = &scene->blur_data;
  if (buff_data->num_passes == num_passes) {
    return;
  }
  buff_data->num_passes = num_passes;
  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
  scene_node_update(&scene->tree.node, NULL);
}

void wlr_scene_set_blur_radius(struct wlr_scene* scene, int radius) {
  struct blur_data* buff_data = &scene->blur_data;
  if (buff_data->radius == radius) {
    return;
  }
  buff_data->radius = radius;
  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
  scene_node_update(&scene->tree.node, NULL);
}

void wlr_scene_set_blur_noise(struct wlr_scene* scene, float noise) {
  struct blur_data* buff_data = &scene->blur_data;
  if (buff_data->noise == noise) {
    return;
  }
  buff_data->noise = noise;
  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
  scene_node_update(&scene->tree.node, NULL);
}

void wlr_scene_set_blur_brightness(struct wlr_scene* scene, float brightness) {
  struct blur_data* buff_data = &scene->blur_data;
  if (buff_data->brightness == brightness) {
    return;
  }
  buff_data->brightness = brightness;
  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
  scene_node_update(&scene->tree.node, NULL);
}

void wlr_scene_set_blur_contrast(struct wlr_scene* scene, float contrast) {
  struct blur_data* buff_data = &scene->blur_data;
  if (buff_data->contrast == contrast) {
    return;
  }
  buff_data->contrast = contrast;
  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
  scene_node_update(&scene->tree.node, NULL);
}

void wlr_scene_set_blur_saturation(struct wlr_scene* scene, float saturation) {
  struct blur_data* buff_data = &scene->blur_data;
  if (buff_data->saturation == saturation) {
    return;
  }
  buff_data->saturation = saturation;
  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
  scene_node_update(&scene->tree.node, NULL);
}

struct wlr_scene_optimized_blur* wlr_scene_optimized_blur_create(struct wlr_scene_tree* parent, int width, int height) {
  struct wlr_scene_optimized_blur* scene_blur = calloc(1, sizeof(*scene_blur));
  if (scene_blur == NULL) {
    return NULL;
  }
  assert(parent);
  scene_node_init(&scene_blur->node, WLR_SCENE_NODE_OPTIMIZED_BLUR, parent);

  scene_blur->width = width;
  scene_blur->height = height;
  scene_blur->dirty = false;
  pixman_region32_init(&scene_blur->pending);
  pixman_region32_init(&scene_blur->consumers);
  pixman_region32_init(&scene_blur->ahead);

  scene_node_update(&scene_blur->node, NULL);

  return scene_blur;
}

void wlr_scene_optimized_blur_set_size(struct wlr_scene_optimized_blur* blur_node, int width, int height) {
  assert(blur_node);
  if (blur_node->width == width && blur_node->height == height) {
    return;
  }

  blur_node->width = width;
  blur_node->height = height;

  wlr_scene_optimized_blur_mark_dirty(blur_node);
}

// ANDROMEDA_BLUR_DEBUG=1 logs every step of the wallpaper blur cache: marks, redraws, skips.
static bool blur_cache_debug(void) {
  static int debug = -1;
  if (debug < 0) {
    const char* env = getenv("ANDROMEDA_BLUR_DEBUG");
    debug = env != NULL && strcmp(env, "1") == 0;
  }
  return debug;
}

static void blur_cache_log_region(const char* what, const pixman_region32_t* region) {
  int count = 0;
  const pixman_box32_t* boxes = pixman_region32_rectangles(region, &count);
  const pixman_box32_t* e = pixman_region32_extents(region);
  char text[512];
  int used = snprintf(text, sizeof(text), "%s: %d rects, extents %dx%d at %d,%d:", what, count, e->x2 - e->x1,
                      e->y2 - e->y1, e->x1, e->y1);
  for (int i = 0; i < count && i < 8 && used > 0 && used < (int)sizeof(text); i++) {
    used += snprintf(text + used, sizeof(text) - used, " [%dx%d at %d,%d]", boxes[i].x2 - boxes[i].x1,
                     boxes[i].y2 - boxes[i].y1, boxes[i].x1, boxes[i].y1);
  }
  wlr_log(WLR_INFO, "blur cache %s", text);
}

void wlr_scene_optimized_blur_mark_dirty(struct wlr_scene_optimized_blur* blur_node) {
  // Skip re-rendering the optimized blur if the blur node is disabled
  if (blur_node && !blur_node->node.enabled) {
    return;
  }

  blur_node->dirty = true;
  if (blur_cache_debug()) {
    wlr_log(WLR_INFO, "blur cache mark whole %dx%d", blur_node->width, blur_node->height);
  }

  scene_node_update(&blur_node->node, NULL);
}

bool wlr_scene_optimized_blur_unsettled(struct wlr_scene_optimized_blur* blur_node) {
  return blur_node->full_blur_due || pixman_region32_not_empty(&blur_node->pending);
}

bool wlr_scene_optimized_blur_settle(struct wlr_scene_optimized_blur* blur_node) {
  if (!blur_node->node.enabled
      || blur_node->dirty
      || !wlr_scene_optimized_blur_unsettled(blur_node)
      || !pixman_region32_not_empty(optimized_blur_consumers(blur_node))) {
    return false;
  }
  if (pixman_region32_not_empty(&blur_node->pending)) {
    // The cache renders whole; on the output only the glass that samples it changes.
    blur_node->settling = true;
    blur_node->dirty = true;
    struct wlr_scene* scene = scene_node_get_root(&blur_node->node);
    pixman_region32_t samples, whole;
    pixman_region32_init(&samples);
    pixman_region32_init(&whole);
    pixman_region32_copy(&samples, optimized_blur_consumers(blur_node));
    optimized_blur_work(blur_node, &whole);
    scene_node_note_update(&blur_node->node);
    scene_update_region(scene, &whole);
    scene_damage_outputs(scene, &samples);
    pixman_region32_fini(&whole);
    pixman_region32_fini(&samples);
  } else {
    // Storing the blur draws nothing on the output: one pixel of damage brings the frame. An opaque node culls the
    // cache node, so only a pixel where that node shows reaches it.
    int shown_len = 0;
    const pixman_box32_t* shown = pixman_region32_rectangles(&blur_node->node.visible, &shown_len);
    if (shown_len == 0) {
      return false;
    }
    blur_node->settling = true;
    pixman_region32_t pixel;
    pixman_region32_init_rect(&pixel, shown[0].x1, shown[0].y1, 1, 1);
    scene_damage_outputs(scene_node_get_root(&blur_node->node), &pixel);
    pixman_region32_fini(&pixel);
  }
  return true;
}

// Only the layout-coordinate area changed: the cache re-renders it grown by the blur reach, and only where a blur node
// samples it.
static void optimized_blur_mark_dirty_area(struct wlr_scene_optimized_blur* blur_node, const pixman_region32_t* area) {
  int x, y;
  if (!blur_node->node.enabled
      || blur_node->dirty
      || !pixman_region32_not_empty(area)
      || !wlr_scene_node_coords(&blur_node->node, &x, &y)) {
    return;
  }
  struct wlr_scene* scene = scene_node_get_root(&blur_node->node);
  const int reach = scene_blur_reach(scene);

  pixman_region32_t grown;
  pixman_region32_init(&grown);
  wlr_region_expand(&grown, area, reach);
  pixman_region32_intersect_rect(&grown, &grown, x, y, blur_node->width, blur_node->height);
  pixman_region32_union(&blur_node->pending, &blur_node->pending, &grown);
  if (blur_cache_debug()) {
    blur_cache_log_region("mark", area);
  }

  // Only parts that a blur node samples need a frame; the rest waits in pending.
  pixman_region32_intersect(&grown, &grown, optimized_blur_consumers(blur_node));
  if (pixman_region32_not_empty(&grown)) {
    scene_node_note_update(&blur_node->node);
    scene_update_region(scene, &grown);
    scene_damage_outputs(scene, &grown);
  }
  pixman_region32_fini(&grown);
}

struct wlr_scene_buffer* wlr_scene_buffer_create(struct wlr_scene_tree* parent, struct wlr_buffer* buffer) {
  struct wlr_scene_buffer* scene_buffer = calloc(1, sizeof(*scene_buffer));
  if (scene_buffer == NULL) {
    return NULL;
  }
  assert(parent);
  scene_node_init(&scene_buffer->node, WLR_SCENE_NODE_BUFFER, parent);

  wl_signal_init(&scene_buffer->events.outputs_update);
  wl_signal_init(&scene_buffer->events.output_enter);
  wl_signal_init(&scene_buffer->events.output_leave);
  wl_signal_init(&scene_buffer->events.output_sample);
  wl_signal_init(&scene_buffer->events.frame_done);

  pixman_region32_init(&scene_buffer->opaque_region);
  pixman_region32_init(&scene_buffer->content_region);
  wl_list_init(&scene_buffer->buffer_release.link);
  wl_list_init(&scene_buffer->renderer_destroy.link);
  scene_buffer->opacity = 1;
  scene_buffer->luminance_multiplier = 1.0f;

  scene_buffer->corners = corner_radii_none();

  scene_buffer->blur = linked_node_init();

  scene_buffer_set_buffer(scene_buffer, buffer);
  scene_node_update(&scene_buffer->node, NULL);

  return scene_buffer;
}

// A commit that changes this share of its buffer counts toward a plane: scrolling text changes about a fifth of a
// window, and a caret, a spinner or a typed line far less.
#define PLANE_CHANGE_SHARE 16

static bool damages_much(const struct wlr_buffer* buffer, const pixman_region32_t* damage) {
  return damage == NULL
      || (uint64_t)region_area(damage) * PLANE_CHANGE_SHARE >= (uint64_t)buffer->width * buffer->height;
}

void wlr_scene_buffer_set_buffer_with_options(
    struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer,
    const struct wlr_scene_buffer_set_buffer_options* options
) {
  const struct wlr_scene_buffer_set_buffer_options default_options = {0};
  if (options == NULL) {
    options = &default_options;
  }

  // specifying a region for a NULL buffer doesn't make sense. We need to know
  // about the buffer to scale the buffer local coordinates down to scene
  // coordinates.
  assert(buffer || !options->damage);

  bool mapped = buffer != NULL;
  bool prev_mapped = scene_buffer->buffer != NULL || scene_buffer->texture != NULL;

  if (!mapped && !prev_mapped) {
    // unmapping already unmapped buffer - noop
    return;
  }

  // if this node used to not be mapped or its previous displayed
  // buffer region will be different from what the new buffer would
  // produce we need to update the node.
  bool update = mapped != prev_mapped;
  if (buffer != NULL && scene_buffer->dst_width == 0 && scene_buffer->dst_height == 0) {
    update = update || scene_buffer->buffer_width != buffer->width || scene_buffer->buffer_height != buffer->height;
  }

  // If this is a buffer change, check if it's a single pixel buffer.
  // Cache that so we can still apply rendering optimisations even when
  // the original buffer has been freed after texture upload. A 1x1 shm
  // buffer can change content in place, so it is checked on each commit.
  if (buffer != scene_buffer->buffer || (buffer != NULL && buffer->width == 1 && buffer->height == 1)) {
    scene_buffer->is_single_pixel_buffer = false;
    struct wlr_client_buffer* client_buffer = NULL;
    if (buffer != NULL) {
      client_buffer = wlr_client_buffer_get(buffer);
    }
    if (client_buffer != NULL && client_buffer->source != NULL) {
      struct wlr_single_pixel_buffer_v1* single_pixel_buffer =
          wlr_single_pixel_buffer_v1_try_from_buffer(client_buffer->source);
      if (single_pixel_buffer != NULL) {
        scene_buffer->is_single_pixel_buffer = true;
        scene_buffer->single_pixel_buffer_color[0] = single_pixel_buffer->r;
        scene_buffer->single_pixel_buffer_color[1] = single_pixel_buffer->g;
        scene_buffer->single_pixel_buffer_color[2] = single_pixel_buffer->b;
        scene_buffer->single_pixel_buffer_color[3] = single_pixel_buffer->a;
      } else if (client_buffer->source->width == 1 && client_buffer->source->height == 1) {
        // A 1x1 shm buffer stretched by a viewport (input-only surfaces) counts as a single pixel when fully
        // transparent, so the scene skips drawing it over the whole output.
        void* data = NULL;
        uint32_t format = 0;
        size_t stride = 0;
        if (wlr_buffer_begin_data_ptr_access(client_buffer->source, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &format,
                                             &stride)) {
          const bool alpha_last_byte = format == DRM_FORMAT_ARGB8888 || format == DRM_FORMAT_ABGR8888;
          if (alpha_last_byte && ((const uint8_t*)data)[3] == 0) {
            scene_buffer->is_single_pixel_buffer = true;
            memset(scene_buffer->single_pixel_buffer_color, 0, sizeof(scene_buffer->single_pixel_buffer_color));
          }
          wlr_buffer_end_data_ptr_access(client_buffer->source);
        }
      }
    }
  }

  if (buffer != NULL && damages_much(buffer, options->damage)) {
    scene_buffer->motion_ms[1] = scene_buffer->motion_ms[0];
    scene_buffer->motion_ms[0] = get_current_time_msec();
  }
  scene_buffer_set_buffer(scene_buffer, buffer);
  scene_buffer_set_texture(scene_buffer, NULL);
  scene_buffer_set_wait_timeline(scene_buffer, options->wait_timeline, options->wait_point);

  // Edge pixels repeat outside the fill box, so buffer damage reaches past what the source maps to.
  if (update
      || (!wlr_box_empty(&scene_buffer->fill_box)
          && (options->damage == NULL || pixman_region32_not_empty(options->damage)))) {
    scene_node_update(&scene_buffer->node, NULL);
    // updating the node will already damage the whole node for us. Return
    // early to not damage again
    return;
  }

  int lx, ly;
  if (!wlr_scene_node_coords(&scene_buffer->node, &lx, &ly)) {
    return;
  }

  pixman_region32_t fallback_damage;
  pixman_region32_init_rect(&fallback_damage, 0, 0, buffer->width, buffer->height);
  const pixman_region32_t* damage = options->damage;
  // A changed texel moves pixels anywhere in the card's bounds.
  if (!damage || scene_buffer->has_perspective) {
    damage = &fallback_damage;
  }

  struct wlr_fbox box = scene_buffer->src_box;
  if (wlr_fbox_empty(&box)) {
    box.x = 0;
    box.y = 0;
    box.width = buffer->width;
    box.height = buffer->height;
  }

  wlr_fbox_transform(&box, &box, scene_buffer->transform, buffer->width, buffer->height);

  float scale_x, scale_y;
  if (scene_buffer->dst_width || scene_buffer->dst_height) {
    scale_x = scene_buffer->dst_width / box.width;
    scale_y = scene_buffer->dst_height / box.height;
  } else {
    scale_x = buffer->width / box.width;
    scale_y = buffer->height / box.height;
  }

  pixman_region32_t trans_damage;
  pixman_region32_init(&trans_damage);
  wlr_region_transform(&trans_damage, damage, scene_buffer->transform, buffer->width, buffer->height);
  pixman_region32_intersect_rect(&trans_damage, &trans_damage, box.x, box.y, box.width, box.height);
  pixman_region32_translate(&trans_damage, -box.x, -box.y);

  // Background content can be covered by a window while its cached blur is
  // still visible through that window. Track damage before visibility culling.
  bool backdrop = false;
  if (!pixman_region32_empty(&trans_damage)) {
    pixman_region32_t layout_damage;
    pixman_region32_init(&layout_damage);
    wlr_region_scale_xy(&layout_damage, &trans_damage, scale_x, scale_y);
    // Linear filtering bleeds a scaled buffer's change into the next pixel.
    wlr_region_expand(&layout_damage, &layout_damage, 1);
    pixman_region32_translate(&layout_damage, lx, ly);
    scene_node_note_damage(&scene_buffer->node, &layout_damage);
    backdrop = scene_damage_is_backdrop(&scene_buffer->node, &layout_damage);
    pixman_region32_fini(&layout_damage);
  }

  struct wlr_scene* scene = scene_node_get_root(&scene_buffer->node);
  struct wlr_scene_output* scene_output;
  wl_list_for_each(scene_output, &scene->outputs, link) {
    float output_scale = scene_output->output->scale;
    float output_scale_x = output_scale * scale_x;
    float output_scale_y = output_scale * scale_y;
    pixman_region32_t output_damage;
    pixman_region32_init(&output_damage);
    wlr_region_scale_xy(&output_damage, &trans_damage, output_scale_x, output_scale_y);

    // One output pixel will match (buffer_scale_x)x(buffer_scale_y) buffer pixels.
    // If the buffer is upscaled on the given axis (output_scale_* > 1.0,
    // buffer_scale_* < 1.0), its contents will bleed into adjacent
    // (ceil(output_scale_* / 2)) output pixels because of linear filtering.
    // Additionally, if the buffer is downscaled (output_scale_* < 1.0,
    // buffer_scale_* > 1.0), and one output pixel matches a non-integer number of
    // buffer pixels, its contents will bleed into neighboring output pixels.
    // Handle both cases by computing buffer_scale_{x,y} and checking if they are
    // integer numbers; ceilf() is used to ensure that the distance is at least 1.
    float buffer_scale_x = 1.0f / output_scale_x;
    float buffer_scale_y = 1.0f / output_scale_y;
    int dist_x = floor(buffer_scale_x) != buffer_scale_x ? (int)ceilf(output_scale_x / 2.0f) : 0;
    int dist_y = floor(buffer_scale_y) != buffer_scale_y ? (int)ceilf(output_scale_y / 2.0f) : 0;
    // TODO: expand with per-axis distances
    wlr_region_expand(&output_damage, &output_damage, dist_x >= dist_y ? dist_x : dist_y);

    pixman_region32_t cull_region;
    pixman_region32_init(&cull_region);
    pixman_region32_copy(&cull_region, &scene_buffer->node.visible);
    scale_region(&cull_region, output_scale, true);
    pixman_region32_translate(&cull_region, -lx * output_scale, -ly * output_scale);
    pixman_region32_intersect(&output_damage, &output_damage, &cull_region);
    pixman_region32_fini(&cull_region);

    pixman_region32_translate(
        &output_damage, (int)round((lx - scene_output->x) * output_scale),
        (int)round((ly - scene_output->y) * output_scale)
    );
    output_to_buffer_coords(&output_damage, scene_output->output);
    const bool on_plane =
        &scene_buffer->node == scene_output->plane_nodes[0] || &scene_buffer->node == scene_output->plane_nodes[1];
    scene_output_damage_from(scene_output, &output_damage, on_plane, backdrop, scene_buffer);
    pixman_region32_fini(&output_damage);
  }

  pixman_region32_fini(&trans_damage);
  pixman_region32_fini(&fallback_damage);
}

void wlr_scene_buffer_set_buffer_with_damage(
    struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer, const pixman_region32_t* damage
) {
  const struct wlr_scene_buffer_set_buffer_options options = {
      .damage = damage,
  };
  wlr_scene_buffer_set_buffer_with_options(scene_buffer, buffer, &options);
}

void wlr_scene_buffer_set_buffer(struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer) {
  wlr_scene_buffer_set_buffer_with_options(scene_buffer, buffer, NULL);
}

void wlr_scene_buffer_set_over_black(struct wlr_scene_buffer* scene_buffer, bool over_black) {
  if (scene_buffer->over_black == over_black) {
    return;
  }
  scene_buffer->over_black = over_black;
  int x, y;
  if (!wlr_scene_node_coords(&scene_buffer->node, &x, &y)) {
    return;
  }
  pixman_region32_t update_region;
  pixman_region32_init(&update_region);
  scene_node_bounds(&scene_buffer->node, x, y, &update_region);
  struct wlr_scene* scene = scene_node_get_root(&scene_buffer->node);
  scene_update_region(scene, &update_region);
  scene_note_layout_change(scene, &update_region);
  pixman_region32_fini(&update_region);
}

void wlr_scene_buffer_set_tint(struct wlr_scene_buffer* scene_buffer, const float color[4]) {
  if (memcmp(scene_buffer->tint, color, sizeof(scene_buffer->tint)) == 0) {
    return;
  }
  memcpy(scene_buffer->tint, color, sizeof(scene_buffer->tint));
  // The optimized blur source draws buffers untinted, so a tint changes no cache an observer keeps.
  scene_node_damage_update(&scene_buffer->node, NULL, false);
}

void wlr_scene_buffer_set_exact_box(struct wlr_scene_buffer* scene_buffer, const struct wlr_fbox* box) {
  const struct wlr_fbox next = box != NULL ? *box : (struct wlr_fbox){0};
  if (wlr_fbox_equal(&scene_buffer->exact_box, &next)) {
    return;
  }
  scene_buffer->exact_box = next;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_content_region(struct wlr_scene_buffer* scene_buffer, const pixman_region32_t* region) {
  if (region != NULL ? scene_buffer->has_content_region && pixman_region32_equal(&scene_buffer->content_region, region)
                     : !scene_buffer->has_content_region) {
    return;
  }
  scene_buffer->has_content_region = region != NULL;
  if (region != NULL) {
    pixman_region32_copy(&scene_buffer->content_region, region);
  } else {
    pixman_region32_clear(&scene_buffer->content_region);
  }
  scene_node_get_root(&scene_buffer->node)->hit_serial++;
  // The commit's damage marks what appeared or went; a later move or hide marks the new area.
  struct wlr_scene_node* node = &scene_buffer->node;
  struct wlr_addon* addon = wlr_addon_find(&node->addons, scene_node_get_root(node), &blur_source_leaf_impl);
  int x, y;
  struct wlr_box bounds;
  if (addon != NULL && wlr_scene_node_coords(node, &x, &y) && wlr_scene_node_effect_bounds(node, &bounds)) {
    struct blur_source_leaf* leaf = wl_container_of(addon, leaf, addon);
    pixman_region32_clear(&leaf->area);
    blur_source_area(node, x, y, &bounds, &leaf->area);
  }
}

void wlr_scene_buffer_set_opaque_region(struct wlr_scene_buffer* scene_buffer, const pixman_region32_t* region) {
  if (pixman_region32_equal(&scene_buffer->opaque_region, region)) {
    return;
  }

  pixman_region32_copy(&scene_buffer->opaque_region, region);

  int x, y;
  if (!wlr_scene_node_coords(&scene_buffer->node, &x, &y)) {
    return;
  }

  pixman_region32_t update_region;
  pixman_region32_init(&update_region);
  scene_node_bounds(&scene_buffer->node, x, y, &update_region);
  struct wlr_scene* scene = scene_node_get_root(&scene_buffer->node);
  scene_update_region(scene, &update_region);
  scene_note_layout_change(scene, &update_region);
  pixman_region32_fini(&update_region);
}

void wlr_scene_buffer_set_source_box(struct wlr_scene_buffer* scene_buffer, const struct wlr_fbox* box) {
  if (wlr_fbox_equal(&scene_buffer->src_box, box)) {
    return;
  }

  if (box != NULL) {
    assert(box->x >= 0 && box->y >= 0 && box->width >= 0 && box->height >= 0);
    scene_buffer->src_box = *box;
  } else {
    scene_buffer->src_box = (struct wlr_fbox){0};
  }

  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_dest_size(struct wlr_scene_buffer* scene_buffer, int width, int height) {
  if (scene_buffer->dst_width == width && scene_buffer->dst_height == height) {
    return;
  }

  assert(width >= 0 && height >= 0);
  scene_buffer->dst_width = width;
  scene_buffer->dst_height = height;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_fill_box(struct wlr_scene_buffer* scene_buffer, const struct wlr_box* box) {
  const struct wlr_box next = box != NULL ? *box : (struct wlr_box){0};
  if (wlr_box_equal(&scene_buffer->fill_box, &next)) {
    return;
  }

  scene_buffer->fill_box = next;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_transform(struct wlr_scene_buffer* scene_buffer, enum wl_output_transform transform) {
  if (scene_buffer->transform == transform) {
    return;
  }

  scene_buffer->transform = transform;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_send_frame_done(struct wlr_scene_buffer* scene_buffer, struct wlr_scene_frame_done_event* event) {
  if (!pixman_region32_empty(&scene_buffer->node.visible)) {
    wl_signal_emit_mutable(&scene_buffer->events.frame_done, event);
  }
}

void wlr_scene_buffer_set_opacity(struct wlr_scene_buffer* scene_buffer, float opacity) {
  if (scene_buffer->opacity == opacity) {
    return;
  }

  assert(opacity >= 0 && opacity <= 1);
  scene_buffer->opacity = opacity;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_filter_mode(struct wlr_scene_buffer* scene_buffer, enum wlr_scale_filter_mode filter_mode) {
  if (scene_buffer->filter_mode == filter_mode) {
    return;
  }

  scene_buffer->filter_mode = filter_mode;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_transfer_function(
    struct wlr_scene_buffer* scene_buffer, enum wlr_color_transfer_function transfer_function
) {
  if (scene_buffer->transfer_function == transfer_function) {
    return;
  }

  scene_buffer->transfer_function = transfer_function;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_primaries(struct wlr_scene_buffer* scene_buffer, enum wlr_color_named_primaries primaries) {
  if (scene_buffer->primaries == primaries) {
    return;
  }

  scene_buffer->primaries = primaries;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_luminance_multiplier(struct wlr_scene_buffer* scene_buffer, float multiplier) {
  assert(isfinite(multiplier) && multiplier > 0.0f);
  if (scene_buffer->luminance_multiplier == multiplier) {
    return;
  }

  scene_buffer->luminance_multiplier = multiplier;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_custom_primaries(
    struct wlr_scene_buffer* scene_buffer, const struct wlr_color_primaries* primaries
) {
  bool enabled = primaries != NULL;
  if (scene_buffer->has_custom_primaries == enabled
      && (!enabled || memcmp(&scene_buffer->custom_primaries, primaries, sizeof(*primaries)) == 0)) {
    return;
  }
  scene_buffer->has_custom_primaries = enabled;
  scene_buffer->custom_primaries = enabled ? *primaries : (struct wlr_color_primaries){0};
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_luminances(
    struct wlr_scene_buffer* scene_buffer, const struct wlr_color_luminances* luminances, bool absolute
) {
  struct wlr_color_luminances value = luminances != NULL ? *luminances : (struct wlr_color_luminances){0};
  if (memcmp(&scene_buffer->luminances, &value, sizeof(value)) == 0 && scene_buffer->absolute_luminance == absolute) {
    return;
  }
  scene_buffer->luminances = value;
  scene_buffer->absolute_luminance = absolute;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_copy_color(struct wlr_scene_buffer* dst, const struct wlr_scene_buffer* src) {
  wlr_scene_buffer_set_transfer_function(dst, src->transfer_function);
  wlr_scene_buffer_set_primaries(dst, src->primaries);
  wlr_scene_buffer_set_custom_primaries(dst, src->has_custom_primaries ? &src->custom_primaries : NULL);
  wlr_scene_buffer_set_luminances(dst, &src->luminances, src->absolute_luminance);
  wlr_scene_buffer_set_luminance_multiplier(dst, src->luminance_multiplier);
  wlr_scene_buffer_set_color_encoding(dst, src->color_encoding);
  wlr_scene_buffer_set_color_range(dst, src->color_range);
}

void wlr_scene_buffer_set_color_encoding(
    struct wlr_scene_buffer* scene_buffer, enum wlr_color_encoding color_encoding
) {
  if (scene_buffer->color_encoding == color_encoding) {
    return;
  }

  scene_buffer->color_encoding = color_encoding;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_color_range(struct wlr_scene_buffer* scene_buffer, enum wlr_color_range color_range) {
  if (scene_buffer->color_range == color_range) {
    return;
  }

  scene_buffer->color_range = color_range;
  scene_node_update(&scene_buffer->node, NULL);
}

inline void wlr_scene_buffer_set_corner_radius(struct wlr_scene_buffer* scene_buffer, int radii) {
  wlr_scene_buffer_set_corner_radii(scene_buffer, corner_radii_all(radii));
}

void wlr_scene_buffer_set_corner_radii(struct wlr_scene_buffer* scene_buffer, struct fx_corner_radii corner_radii) {
  if (fx_corner_radii_eq(scene_buffer->corners, corner_radii)) {
    return;
  }

  scene_buffer->corners = corner_radii;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_corner_box(struct wlr_scene_buffer* scene_buffer, const struct wlr_box* box) {
  const struct wlr_box next = box != NULL ? *box : (struct wlr_box){0};
  if (wlr_box_equal(&scene_buffer->corner_box, &next)) {
    return;
  }

  scene_buffer->corner_box = next;
  scene_node_update(&scene_buffer->node, NULL);
}

// Integer bounds, in the homography's space, of everything the perspective draw paints.
static bool perspective_bounds(const struct wlr_scene_buffer_perspective* p, struct wlr_box* bounds) {
  const float ring_reach = fmaxf(p->border_width, 0.0f) + fmaxf(p->halo_width, 0.0f);
  if (!fx_perspective_texture_bounds(p->homography, p->card_width, p->card_height, ring_reach, bounds)) {
    return false;
  }
  int x2 = bounds->x + bounds->width;
  int y2 = bounds->y + bounds->height;
  for (int i = 0; i < p->shadow_count && i < 2; i++) {
    struct wlr_box shadow;
    if (!fx_perspective_shadow_bounds(
            p->homography, p->card_width, p->card_height, 0.0f, p->shadows[i].offset_y, p->shadows[i].blur_sigma,
            &shadow
        )) {
      continue;
    }
    bounds->x = shadow.x < bounds->x ? shadow.x : bounds->x;
    bounds->y = shadow.y < bounds->y ? shadow.y : bounds->y;
    x2 = shadow.x + shadow.width > x2 ? shadow.x + shadow.width : x2;
    y2 = shadow.y + shadow.height > y2 ? shadow.y + shadow.height : y2;
  }
  bounds->width = x2 - bounds->x;
  bounds->height = y2 - bounds->y;
  return true;
}

bool wlr_scene_buffer_set_perspective(
    struct wlr_scene_buffer* scene_buffer, const struct wlr_scene_buffer_perspective* perspective
) {
  if (perspective == NULL) {
    if (!scene_buffer->has_perspective) {
      return true;
    }
    scene_buffer->has_perspective = false;
    memset(&scene_buffer->perspective, 0, sizeof(scene_buffer->perspective));
    scene_buffer->dst_width = 0;
    scene_buffer->dst_height = 0;
    scene_node_update(&scene_buffer->node, NULL);
    return true;
  }

  struct wlr_box bounds;
  if (!perspective_bounds(perspective, &bounds)) {
    return false;
  }

  // The node sits at the bounds origin, so its homography is relative to that corner.
  struct wlr_scene_buffer_perspective next = *perspective;
  for (int i = 0; i < 3; i++) {
    next.homography[i] -= (float)bounds.x * next.homography[6 + i];
    next.homography[3 + i] -= (float)bounds.y * next.homography[6 + i];
  }

  const bool moved = scene_buffer->node.x != bounds.x || scene_buffer->node.y != bounds.y;
  if (!moved
      && scene_buffer->has_perspective
      && scene_buffer->dst_width == bounds.width
      && scene_buffer->dst_height == bounds.height
      && memcmp(&scene_buffer->perspective, &next, sizeof(next)) == 0) {
    return true;
  }

  scene_buffer->has_perspective = true;
  scene_buffer->perspective = next;
  scene_buffer->dst_width = bounds.width;
  scene_buffer->dst_height = bounds.height;
  if (moved) {
    wlr_scene_node_set_position(&scene_buffer->node, bounds.x, bounds.y);
  } else {
    scene_node_update(&scene_buffer->node, NULL);
  }
  return true;
}

static struct wlr_texture*
scene_buffer_get_texture(struct wlr_scene_buffer* scene_buffer, struct wlr_renderer* renderer) {
  if (scene_buffer->buffer == NULL || scene_buffer->texture != NULL) {
    return scene_buffer->texture;
  }

  struct wlr_client_buffer* client_buffer = wlr_client_buffer_get(scene_buffer->buffer);
  if (client_buffer != NULL) {
    return client_buffer->texture;
  }

  struct wlr_texture* texture = wlr_texture_from_buffer(renderer, scene_buffer->buffer);
  if (texture != NULL && scene_buffer->own_buffer) {
    scene_buffer->own_buffer = false;
    wlr_buffer_unlock(scene_buffer->buffer);
  }
  scene_buffer_set_texture(scene_buffer, texture);
  return texture;
}

void scene_node_get_size(struct wlr_scene_node* node, int* width, int* height) {
  *width = 0;
  *height = 0;

  switch (node->type) {
  case WLR_SCENE_NODE_TREE:
    return;
  case WLR_SCENE_NODE_RECT:;
    struct wlr_scene_rect* scene_rect = wlr_scene_rect_from_node(node);
    *width = scene_rect->width;
    *height = scene_rect->height;
    break;
  case WLR_SCENE_NODE_BORDER:;
    struct wlr_scene_border* scene_border = wlr_scene_border_from_node(node);
    *width = scene_border->width;
    *height = scene_border->height;
    break;
  case WLR_SCENE_NODE_BUFFER:;
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);
    if (scene_buffer->dst_width > 0 && scene_buffer->dst_height > 0) {
      *width = scene_buffer->dst_width;
      *height = scene_buffer->dst_height;
    } else {
      *width = scene_buffer->buffer_width;
      *height = scene_buffer->buffer_height;
      wlr_output_transform_coords(scene_buffer->transform, width, height);
    }
    break;
  case WLR_SCENE_NODE_SHADOW:;
    struct wlr_scene_shadow* scene_shadow = wlr_scene_shadow_from_node(node);
    *width = scene_shadow->width;
    *height = scene_shadow->height;
    break;
  case WLR_SCENE_NODE_OPTIMIZED_BLUR:;
    struct wlr_scene_optimized_blur* scene_blur = wlr_scene_optimized_blur_from_node(node);
    *width = scene_blur->width;
    *height = scene_blur->height;
    break;
  case WLR_SCENE_NODE_BLUR:;
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    *width = blur->width;
    *height = blur->height;
    break;
  }
}

void wlr_scene_node_set_capture_excluded(struct wlr_scene_node* node, bool excluded) {
  struct wlr_addon* mark = capture_excluded_mark(node);
  if ((mark != NULL) == excluded) {
    return;
  }
  if (excluded) {
    mark = calloc(1, sizeof(*mark));
    if (mark == NULL) {
      wlr_log(WLR_ERROR, "Cannot exclude a node from captures: out of memory");
      abort();
    }
    wlr_addon_init(mark, &node->addons, &capture_excluded_impl, &capture_excluded_impl);
    capture_excluded_count++;
  } else {
    capture_excluded_destroy(mark);
  }
  scene_node_update(node, NULL);
}

void wlr_scene_node_set_enabled(struct wlr_scene_node* node, bool enabled) {
  if (node->enabled == enabled) {
    return;
  }

  int x, y;
  pixman_region32_t visible;
  pixman_region32_init(&visible);
  if (wlr_scene_node_coords(node, &x, &y)) {
    scene_node_visibility(node, &visible);
  }

  node->enabled = enabled;

  scene_node_update(node, &visible);
  // A disabled cache took no marks, so it is stale when it shows again.
  if (enabled && node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
    wlr_scene_optimized_blur_mark_dirty(wlr_scene_optimized_blur_from_node(node));
  }
  if (enabled && wlr_scene_node_coords(node, &x, &y)) {
    scene_node_warm_window_glass(node);
  }
}

void wlr_scene_node_set_position(struct wlr_scene_node* node, int x, int y) {
  if (node->x == x && node->y == y) {
    return;
  }

  node->x = x;
  node->y = y;
  scene_node_update(node, NULL);
  if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
    wlr_scene_optimized_blur_mark_dirty(wlr_scene_optimized_blur_from_node(node));
  }
}

void wlr_scene_node_place_above(struct wlr_scene_node* node, struct wlr_scene_node* sibling) {
  assert(node != sibling);
  assert(node->parent == sibling->parent);

  if (node->link.prev == &sibling->link) {
    return;
  }

  wl_list_remove(&node->link);
  wl_list_insert(&sibling->link, &node->link);
  scene_node_update_from(node, NULL, true);
}

void wlr_scene_node_place_below(struct wlr_scene_node* node, struct wlr_scene_node* sibling) {
  assert(node != sibling);
  assert(node->parent == sibling->parent);

  if (node->link.next == &sibling->link) {
    return;
  }

  wl_list_remove(&node->link);
  wl_list_insert(sibling->link.prev, &node->link);
  scene_node_update_from(node, NULL, true);
}

void wlr_scene_node_raise_to_top(struct wlr_scene_node* node) {
  struct wlr_scene_node* current_top = wl_container_of(node->parent->children.prev, current_top, link);
  if (node == current_top) {
    return;
  }
  wlr_scene_node_place_above(node, current_top);
}

void wlr_scene_node_lower_to_bottom(struct wlr_scene_node* node) {
  struct wlr_scene_node* current_bottom = wl_container_of(node->parent->children.next, current_bottom, link);
  if (node == current_bottom) {
    return;
  }
  wlr_scene_node_place_below(node, current_bottom);
}

void wlr_scene_node_reparent(struct wlr_scene_node* node, struct wlr_scene_tree* new_parent) {
  assert(new_parent != NULL);

  if (node->parent == new_parent) {
    return;
  }

  /* Ensure that a node cannot become its own ancestor */
  for (struct wlr_scene_tree* ancestor = new_parent; ancestor != NULL; ancestor = ancestor->node.parent) {
    assert(&ancestor->node != node);
  }

  int x, y;
  pixman_region32_t visible;
  pixman_region32_init(&visible);
  if (wlr_scene_node_coords(node, &x, &y)) {
    scene_node_visibility(node, &visible);
  }

  // The usual update runs after reparenting, so notify the old ancestry while
  // the node still belongs to it. Both cached backgrounds may have changed.
  scene_node_note_update(node);
  wl_list_remove(&node->link);
  node->parent = new_parent;
  wl_list_insert(new_parent->children.prev, &node->link);
  scene_node_update_from(node, &visible, true);
  scene_node_update_surface_opacity(node);
  if (wlr_scene_node_coords(node, &x, &y)) {
    scene_node_warm_window_glass(node);
  }
}

bool wlr_scene_node_coords(struct wlr_scene_node* node, int* lx_ptr, int* ly_ptr) {
  assert(node);

  int lx = 0, ly = 0;
  bool enabled = true;
  while (true) {
    lx += node->x;
    ly += node->y;
    enabled = enabled && node->enabled;
    if (node->parent == NULL) {
      break;
    }

    node = &node->parent->node;
  }

  *lx_ptr = lx;
  *ly_ptr = ly;
  return enabled;
}

static void scene_node_for_each_scene_buffer(
    struct wlr_scene_node* node, int lx, int ly, wlr_scene_buffer_iterator_func_t user_iterator, void* user_data
) {
  if (!node->enabled) {
    return;
  }

  lx += node->x;
  ly += node->y;

  if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);
    user_iterator(scene_buffer, lx, ly, user_data);
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) {
      scene_node_for_each_scene_buffer(child, lx, ly, user_iterator, user_data);
    }
  }
}

void wlr_scene_node_for_each_buffer(
    struct wlr_scene_node* node, wlr_scene_buffer_iterator_func_t user_iterator, void* user_data
) {
  scene_node_for_each_scene_buffer(node, 0, 0, user_iterator, user_data);
}

void wlr_scene_node_import_client_buffers(struct wlr_scene_node* node, struct wlr_renderer* renderer) {
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
      wlr_scene_node_import_client_buffers(child, renderer);
    }
    return;
  }
  if (node->type != WLR_SCENE_NODE_BUFFER) {
    return;
  }
  struct wlr_buffer* buffer = wlr_scene_buffer_from_node(node)->buffer;
  struct wlr_client_buffer* client = buffer != NULL ? wlr_client_buffer_get(buffer) : NULL;
  if (client == NULL || client->source == NULL || (client->texture != NULL && client->texture->renderer == renderer)) {
    return;
  }
  struct wlr_texture* texture = wlr_texture_from_buffer(renderer, client->source);
  if (texture == NULL) {
    return;
  }
  // The old texture goes with its renderer, whose context may be lost.
  client->texture = texture;
  wl_list_remove(&client->renderer_destroy.link);
  wl_signal_add(&renderer->events.destroy, &client->renderer_destroy);
}

struct node_at_data {
  const struct wlr_scene_node* excluded;
  double lx, ly;
  double rx, ry;
  struct wlr_scene_node* node;
};

static bool
scene_node_at_iterator(struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* acc_clip, void* data) {
  struct node_at_data* at_data = data;
  if (at_data->excluded != NULL) {
    for (const struct wlr_scene_node* parent = node; parent != NULL;
         parent = parent->parent ? &parent->parent->node : NULL) {
      if (parent == at_data->excluded) {
        return false;
      }
    }
  }

  if (acc_clip != NULL && !pixman_region32_contains_point(acc_clip, floor(at_data->lx), floor(at_data->ly), NULL)) {
    // Clipped away: the point falls through to whatever is below.
    return false;
  }

  double rx = at_data->lx - lx;
  double ry = at_data->ly - ly;

  if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);

    if (scene_buffer->point_accepts_input && !scene_buffer->point_accepts_input(scene_buffer, &rx, &ry)) {
      return false;
    }
  } else if (node->type == WLR_SCENE_NODE_RECT) {
    struct wlr_scene_rect* rect = wlr_scene_rect_from_node(node);
    if (!rect->accepts_input) {
      return false;
    } else if (
        !wlr_box_empty(&rect->clipped_region.area) && wlr_box_contains_point(&rect->clipped_region.area, rx, ry)
    ) {
      // Inside clipped region
      return false;
    }
  } else if (
      node->type == WLR_SCENE_NODE_BORDER
      || node->type == WLR_SCENE_NODE_SHADOW
      || node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR
      || node->type == WLR_SCENE_NODE_BLUR
  ) {
    // Disable interaction
    return false;
  }

  at_data->rx = rx;
  at_data->ry = ry;
  at_data->node = node;
  return true;
}

struct wlr_scene_node* wlr_scene_node_at(struct wlr_scene_node* node, double lx, double ly, double* nx, double* ny) {
  return wlr_scene_node_at_excluding(node, lx, ly, nx, ny, NULL);
}

struct wlr_scene_node* wlr_scene_node_at_excluding(
    struct wlr_scene_node* node, double lx, double ly, double* nx, double* ny, const struct wlr_scene_node* excluded
) {
  struct wlr_box box = {.x = floor(lx), .y = floor(ly), .width = 1, .height = 1};

  struct node_at_data data = {.excluded = excluded, .lx = lx, .ly = ly};

  if (scene_nodes_in_box(node, &box, scene_node_at_iterator, &data)) {
    if (nx) {
      *nx = data.rx;
    }
    if (ny) {
      *ny = data.ry;
    }
    return data.node;
  }

  return NULL;
}

struct render_list_entry {
  struct wlr_scene_node* node;
  bool highlight_transparent_region;
  int x, y;
};

static float
get_luminance_multiplier(const struct wlr_color_luminances* src_lum, const struct wlr_color_luminances* dst_lum) {
  return (dst_lum->reference / src_lum->reference) * (src_lum->max / dst_lum->max);
}

static const void* workspace_group(struct wlr_scene_node* node) {
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_animation* animation = scene_animation_get(node);
    if (animation != NULL && animation->isolation_group != NULL) {
      return animation->isolation_group;
    }
  }
  return NULL;
}

static bool workspace_repeated(struct wlr_scene_node* node, const struct render_data* data) {
  return data->workspace_second && (data->workspace_same || workspace_group(node) == NULL);
}

static bool excluded_from_backdrop(struct wlr_scene_node* node, const void* group) {
  if (group == NULL) {
    return false;
  }
  const void* owner = workspace_group(node);
  return owner != NULL && owner != group;
}

static void render_background(
    struct wlr_render_pass* render_pass, const struct wlr_scene* scene, const struct wlr_buffer* buffer,
    const pixman_region32_t* clip, enum wlr_render_blend_mode blend_mode
);

static void scene_entry_render(struct render_list_entry* entry, const struct render_data* data);

// A window handed to the glass under it, which draws what it can of the window in its own draw.
struct joined_window {
  const struct fx_render_texture_options* options;
  pixman_region32_t drawn; // buffer coordinates
};

static void scene_entry_render_joined(
    struct render_list_entry* entry, const struct render_data* data, struct render_list_entry* glass,
    struct joined_window* window
);

// Draws what lies under the optimized blur node into the pass target (the cache's sharp buffer) within `region`
// (buffer coordinates), ignoring what covers it on screen. The blur reads past its clip by the kernel reach; on the
// frame those pixels can hold windows, cards or an older frame, and the cache would keep them.
static void render_optimized_source(
    struct render_list_entry* cache_entry, const struct render_data* data, const pixman_region32_t* region
) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  render_background(data->render_pass, data->output->scene, pass->buffer->buffer, region, WLR_RENDER_BLEND_MODE_NONE);
  struct render_data below = *data;
  pixman_region32_init(&below.damage);
  pixman_region32_copy(&below.damage, region);
  below.planes = NULL;
  below.sampled_earlier = true;
  below.optimized_source = true;
  for (struct render_list_entry* e = data->entries + data->entry_count - 1; e > cache_entry; e--) {
    struct wlr_scene_node* node = e->node;
    // One cache serves the display and the capture copy, so it never holds what captures leave out.
    if (node->type == WLR_SCENE_NODE_BLUR || node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR
        || wlr_scene_node_capture_excluded(node)) {
      continue;
    }
    int width = 0, height = 0;
    scene_node_get_size(node, &width, &height);
    pixman_region32_t visible;
    pixman_region32_init(&visible);
    pixman_region32_copy(&visible, &node->visible);
    pixman_region32_fini(&node->visible);
    pixman_region32_init_rect(&node->visible, e->x, e->y, width, height);
    scene_entry_render(e, &below);
    pixman_region32_fini(&node->visible);
    node->visible = visible;
  }
  pixman_region32_fini(&below.damage);
}

// The part of `entry` this frame draws, in buffer coordinates. The caller initializes and finishes the region.
// By the bounds alone, a pixel wider than any rounding: what the node shows lies outside the damage.
static bool entry_misses_damage(const struct render_list_entry* entry, const struct render_data* data) {
  const pixman_region32_t* visible = &entry->node->visible;
  if (pixman_region32_empty(visible) || pixman_region32_empty(&data->damage)) {
    return true;
  }
  const pixman_box32_t* shown = pixman_region32_extents(visible);
  struct wlr_box box = {
      .x = (int)floorf((float)(shown->x1 - data->logical.x) * data->scale) - 1,
      .y = (int)floorf((float)(shown->y1 - data->logical.y) * data->scale) - 1,
  };
  box.width = (int)ceilf((float)(shown->x2 - data->logical.x) * data->scale) + 1 - box.x;
  box.height = (int)ceilf((float)(shown->y2 - data->logical.y) * data->scale) + 1 - box.y;
  wlr_box_transform(
      &box, &box, wlr_output_transform_invert(data->transform), data->trans_width, data->trans_height
  );
  box.x += data->capture_x;
  box.y += data->capture_y;
  const pixman_box32_t* damage = pixman_region32_extents(&data->damage);
  return box.x >= damage->x2 || box.x + box.width <= damage->x1 || box.y >= damage->y2
      || box.y + box.height <= damage->y1;
}

static void entry_render_region(
    const struct render_list_entry* entry, const struct render_data* data, pixman_region32_t* render_region
) {
  struct wlr_scene_node* node = entry->node;
  pixman_region32_copy(render_region, &node->visible);
  pixman_region32_translate(render_region, -data->logical.x, -data->logical.y);
  // Blur draws the raw backdrop: the 1 px safety expansion for fractional scales would show it outside its clip.
  logical_to_buffer_coords(render_region, data, node->type != WLR_SCENE_NODE_BLUR);
  pixman_region32_intersect(render_region, render_region, &data->damage);
  if (data->planes != NULL && entry >= data->planes->window) {
    pixman_region32_intersect(render_region, render_region, &data->planes->clip);
  }
  if (data->faded_entry != NULL && !data->optimized_source && data->entries <= data->faded_entry
      && entry > data->faded_entry && entry < data->entries + data->entry_count
      && node->type != WLR_SCENE_NODE_OPTIMIZED_BLUR) {
    pixman_region32_subtract(render_region, render_region, &data->faded);
  }
  if (data->corners_kept && entry > data->corner_entry && entry < data->entries + data->entry_count
      && !data->optimized_source && !data->shadow_capture && data->backdrop_group == NULL) {
    pixman_region32_subtract(render_region, render_region, &data->output->corners.region);
  }
  if (node->type == WLR_SCENE_NODE_BUFFER && wlr_scene_buffer_from_node(node)->has_content_region) {
    // The buffer draws nothing outside its content region, so a mostly transparent surface costs only its content.
    pixman_region32_t content;
    pixman_region32_init(&content);
    pixman_region32_copy(&content, &wlr_scene_buffer_from_node(node)->content_region);
    pixman_region32_translate(&content, entry->x - data->logical.x, entry->y - data->logical.y);
    logical_to_buffer_coords(&content, data, true);
    pixman_region32_intersect(render_region, render_region, &content);
    pixman_region32_fini(&content);
  }
}

// The largest upright box inside `box` turned by `rotation` radians about its centre.
static struct wlr_box rotated_inner_box(struct wlr_fbox box, float rotation) {
  const double s = fabs(sin(rotation));
  const double c = fabs(cos(rotation));
  const double w = box.width;
  const double h = box.height;
  const double longer = fmax(w, h);
  const double shorter = fmin(w, h);
  double inner_w = 0.0;
  double inner_h = 0.0;
  if (shorter <= 2.0 * s * c * longer || fabs(s - c) < 1e-9) {
    // Two corners of the inner box touch the longer sides only.
    const double half = 0.5 * shorter;
    inner_w = w >= h ? half / s : half / c;
    inner_h = w >= h ? half / c : half / s;
  } else {
    const double cos_2a = c * c - s * s;
    inner_w = (w * c - h * s) / cos_2a;
    inner_h = (h * c - w * s) / cos_2a;
  }
  const double cx = box.x + w * 0.5;
  const double cy = box.y + h * 0.5;
  const int x1 = (int)ceil(cx - inner_w * 0.5);
  const int y1 = (int)ceil(cy - inner_h * 0.5);
  return (struct wlr_box){
      .x = x1,
      .y = y1,
      .width = (int)fmax(0.0, floor(cx + inner_w * 0.5) - x1),
      .height = (int)fmax(0.0, floor(cy + inner_h * 0.5) - y1),
  };
}

// Row-major 3x3 affine map from output-local logical coordinates to render-target pixels.
static void logical_to_buffer_matrix(float m[9], const struct render_data* data) {
  const float w = data->trans_width, h = data->trans_height;
  float t[9];
  switch (wlr_output_transform_invert(data->transform)) {
  case WL_OUTPUT_TRANSFORM_90:
    memcpy(t, (float[9]){0, -1, h, 1, 0, 0, 0, 0, 1}, sizeof(t));
    break;
  case WL_OUTPUT_TRANSFORM_180:
    memcpy(t, (float[9]){-1, 0, w, 0, -1, h, 0, 0, 1}, sizeof(t));
    break;
  case WL_OUTPUT_TRANSFORM_270:
    memcpy(t, (float[9]){0, 1, 0, -1, 0, w, 0, 0, 1}, sizeof(t));
    break;
  case WL_OUTPUT_TRANSFORM_FLIPPED:
    memcpy(t, (float[9]){-1, 0, w, 0, 1, 0, 0, 0, 1}, sizeof(t));
    break;
  case WL_OUTPUT_TRANSFORM_FLIPPED_90:
    memcpy(t, (float[9]){0, 1, 0, 1, 0, 0, 0, 0, 1}, sizeof(t));
    break;
  case WL_OUTPUT_TRANSFORM_FLIPPED_180:
    memcpy(t, (float[9]){1, 0, 0, 0, -1, h, 0, 0, 1}, sizeof(t));
    break;
  case WL_OUTPUT_TRANSFORM_FLIPPED_270:
    memcpy(t, (float[9]){0, -1, h, -1, 0, w, 0, 0, 1}, sizeof(t));
    break;
  case WL_OUTPUT_TRANSFORM_NORMAL:
  default:
    memcpy(t, (float[9]){1, 0, 0, 0, 1, 0, 0, 0, 1}, sizeof(t));
    break;
  }
  const float scale_matrix[9] = {data->scale, 0, 0, 0, data->scale, 0, 0, 0, 1};
  const float capture_matrix[9] = {1, 0, (float)data->capture_x, 0, 1, (float)data->capture_y, 0, 0, 1};
  float scaled_transform[9];
  wlr_matrix_multiply(scaled_transform, t, scale_matrix);
  wlr_matrix_multiply(m, capture_matrix, scaled_transform);
}

// Draws a perspective card node: its shadows, then the texture through the homography. (x, y) is the node's
// output-local logical position and `region` the buffer-space area still to paint.
static void scene_buffer_render_perspective(
    struct fx_gles_render_pass* fx_pass, struct wlr_scene_buffer* scene_buffer, struct wlr_texture* texture, int x,
    int y, const struct render_data* data, const pixman_region32_t* region
) {
  const struct wlr_scene_buffer_perspective* p = &scene_buffer->perspective;

  float to_buffer[9];
  logical_to_buffer_matrix(to_buffer, data);
  const float place[9] = {1, 0, (float)x, 0, 1, (float)y, 0, 0, 1};
  float placed[9], homography[9];
  wlr_matrix_multiply(placed, to_buffer, place);
  wlr_matrix_multiply(homography, placed, p->homography);

  const float shadow_radius =
      fmaxf(fmaxf(p->corner_radii[0], p->corner_radii[1]), fmaxf(p->corner_radii[2], p->corner_radii[3]));
  for (int i = 0; i < p->shadow_count && i < 2; i++) {
    const struct wlr_scene_buffer_perspective_shadow* shadow = &p->shadows[i];
    struct fx_render_perspective_shadow_options shadow_options = {
        .clip = region,
        .card_width = p->card_width,
        .card_height = p->card_height,
        .offset_y = shadow->offset_y,
        .corner_radius = shadow_radius,
        .blur_sigma = shadow->blur_sigma,
        .color = {shadow->color[0], shadow->color[1], shadow->color[2], shadow->color[3] * scene_buffer->opacity},
    };
    memcpy(shadow_options.homography, homography, sizeof(homography));
    fx_render_pass_add_perspective_box_shadow(fx_pass, &shadow_options);
  }

  enum wlr_color_named_primaries named_primaries = scene_buffer->primaries;
  if (named_primaries == 0) {
    named_primaries = WLR_COLOR_NAMED_PRIMARIES_SRGB;
  }
  struct wlr_color_primaries primaries;
  wlr_color_primaries_from_named(&primaries, named_primaries);

  struct fx_render_perspective_texture_options options =
      fx_render_perspective_texture_options_default(&(struct wlr_render_texture_options){
          .texture = texture,
          .src_box = scene_buffer->src_box,
          .clip = region,
          .alpha = &scene_buffer->opacity,
          .filter_mode = scene_buffer->filter_mode,
          .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
          .transfer_function = scene_buffer->transfer_function,
          .primaries = &primaries,
          .color_encoding = scene_buffer->color_encoding,
          .color_range = scene_buffer->color_range,
      });
  options.sample_box = scene_buffer->src_box;
  memcpy(options.homography, homography, sizeof(options.homography));
  options.card_width = p->card_width;
  options.card_height = p->card_height;
  options.corners = (struct fx_corner_fradii){
      .top_left = p->corner_radii[0],
      .top_right = p->corner_radii[1],
      .bottom_right = p->corner_radii[2],
      .bottom_left = p->corner_radii[3],
  };
  options.border_width = p->border_width;
  options.border_color =
      (struct wlr_render_color){p->border_color[0], p->border_color[1], p->border_color[2], p->border_color[3]};
  options.halo_width = p->halo_width;
  options.halo_color =
      (struct wlr_render_color){p->halo_color[0], p->halo_color[1], p->halo_color[2], p->halo_color[3]};
  options.hairline_width = p->hairline_width;
  options.hairline_color =
      (struct wlr_render_color){p->hairline_color[0], p->hairline_color[1], p->hairline_color[2], p->hairline_color[3]};
  options.hollow = p->hollow;
  fx_render_pass_add_perspective_texture(fx_pass, &options);
}

// The render px that lie wholly inside the opaque region of `node` at output-local `x`, `y`. The rest of the node scales
// outward instead of the region inward, so no row between two of its rectangles is lost.
static void declared_opaque_region(
    struct wlr_scene_node* node, int x, int y, const struct render_data* data, pixman_region32_t* out
) {
  pixman_region32_t opaque;
  pixman_region32_init(&opaque);
  scene_node_opaque_region(data->effects, node, x, y, &opaque);
  if (pixman_region32_not_empty(&opaque)) {
    struct wlr_box box = {.x = x, .y = y};
    scene_node_get_size(node, &box.width, &box.height);
    pixman_region32_t rest;
    pixman_region32_init_rect(&rest, box.x, box.y, box.width, box.height);
    pixman_region32_subtract(&rest, &rest, &opaque);
    logical_to_buffer_coords(&rest, data, false);
    transform_output_box(&box, data);
    pixman_region32_union_rect(out, out, box.x, box.y, box.width, box.height);
    pixman_region32_subtract(out, out, &rest);
    pixman_region32_fini(&rest);
  }
  pixman_region32_fini(&opaque);
}

static void scene_entry_render(struct render_list_entry* entry, const struct render_data* data) {
  scene_entry_render_joined(entry, data, NULL, NULL);
}

// `glass`: the glass right under this window (glass_joins_window), drawn here first. `window`: the window over this
// glass.
static void scene_entry_render_joined(
    struct render_list_entry* entry, const struct render_data* data, struct render_list_entry* glass,
    struct joined_window* window
) {
  struct wlr_scene_node* node = entry->node;
  // Backdrop effects are not part of a window's shadow caster. Shadows are
  // also excluded, preventing a shadow from recursively casting another one.
  if (data->shadow_capture
      && (node->type == WLR_SCENE_NODE_SHADOW
          || node->type == WLR_SCENE_NODE_BLUR
          || node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR)) {
    return;
  }
  if (entry_misses_damage(entry, data)) {
    return;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(data->render_pass);

  pixman_region32_t render_region;
  pixman_region32_init(&render_region);
  entry_render_region(entry, data, &render_region);
  if (pixman_region32_empty(&render_region)) {
    pixman_region32_fini(&render_region);
    return;
  }

  int x = entry->x - data->logical.x;
  int y = entry->y - data->logical.y;

  struct wlr_box dst_box = {
      .x = x,
      .y = y,
  };
  scene_node_get_size(node, &dst_box.width, &dst_box.height);
  transform_output_box(&dst_box, data);

  pixman_region32_t opaque;
  pixman_region32_init(&opaque);
  scene_node_opaque_region(data->effects, node, x, y, &opaque);
  logical_to_buffer_coords(&opaque, data, false);
  pixman_region32_subtract(&opaque, &render_region, &opaque);

  enum wl_output_transform node_transform = wlr_output_transform_compose(WL_OUTPUT_TRANSFORM_NORMAL, data->transform);

  struct wlr_scene* scene = data->output->scene;
  struct scene_light* light =
      node->type == WLR_SCENE_NODE_RECT && data->effects != NULL && data->effects->light_layer != NULL
      ? scene_light_from_node(node)
      : NULL;
  switch (node->type) {
  case WLR_SCENE_NODE_TREE:
    assert(false);
    break;
  case WLR_SCENE_NODE_RECT:;
    if (light != NULL) {
      if (light->source != NULL && light->source->shaders[FX_SLOT_BORDER_EFFECT] != NULL) {
        fx_render_pass_add_effect_light(
            fx_pass, light->cache, &light->source->parameters[FX_SLOT_BORDER_EFFECT].light, &dst_box, &render_region
        );
      }
      break;
    }
    struct wlr_scene_rect* scene_rect = wlr_scene_rect_from_node(node);
    if (scene_rect->skip_when_covered && scene_rect_covered_by_siblings(scene_rect)) {
      break;
    }
    struct fx_corner_radii rect_corners = scene_rect->corners;

    fx_corner_radii_transform(node_transform, &rect_corners);

    struct wlr_box rect_clipped_region_box = scene_rect->clipped_region.area;
    struct fx_corner_radii rect_clipped_corners = scene_rect->clipped_region.corners;

    // Node relative -> Root relative
    rect_clipped_region_box.x += x;
    rect_clipped_region_box.y += y;

    transform_output_box(&rect_clipped_region_box, data);
    fx_corner_radii_transform(node_transform, &rect_clipped_corners);

    struct fx_render_rect_options rect_options = {
        .base =
            {
                .box = dst_box,
                .color =
                    {
                        .r = scene_rect->color[0],
                        .g = scene_rect->color[1],
                        .b = scene_rect->color[2],
                        .a = scene_rect->color[3],
                    },
                .clip = &render_region,
            },
        .clipped_region = {
            .area = rect_clipped_region_box,
            .corners = fx_corner_radii_scale(rect_clipped_corners, data->scale),
        },
    };

    if (scene_rect->ring > 0) {
      // The hole is the shape inset by `ring` render pixels, so the ring stays one device pixel at any scale.
      const int ring = scene_rect->ring;
      const struct fx_corner_fradii outer = fx_corner_radii_scale(rect_corners, data->scale);
      rect_options.clipped_region.area = (struct wlr_box){
          .x = dst_box.x + ring, .y = dst_box.y + ring, .width = dst_box.width - 2 * ring,
          .height = dst_box.height - 2 * ring,
      };
      rect_options.clipped_region.corners = (struct fx_corner_fradii){
          .top_left = fmaxf(0.0F, outer.top_left - (float)ring),
          .top_right = fmaxf(0.0F, outer.top_right - (float)ring),
          .bottom_right = fmaxf(0.0F, outer.bottom_right - (float)ring),
          .bottom_left = fmaxf(0.0F, outer.bottom_left - (float)ring),
      };
    }
    // TODO: Use the base wlr_render_pass_add_rect as a fast-path in the future
    if (!fx_corner_radii_is_empty(&rect_corners)) {
      struct fx_render_rounded_rect_options rounded_rect_options = {
          .base = rect_options.base,
          .corners = fx_corner_radii_scale(rect_corners, data->scale),
          .clipped_region = rect_options.clipped_region,
          .fade = scene_rect->fade,
      };
      if (scene_rect->fade > 0.0F) {
        // The visual top and bottom centres in render coords, so rotated outputs still fade downward.
        struct wlr_box top = {.x = x + scene_rect->width / 2, .y = y, .width = 1, .height = 1};
        struct wlr_box bottom = {.x = top.x, .y = y + scene_rect->height - 1, .width = 1, .height = 1};
        transform_output_box(&top, data);
        transform_output_box(&bottom, data);
        rounded_rect_options.fade_from[0] = (float)top.x + (float)top.width * 0.5F;
        rounded_rect_options.fade_from[1] = (float)top.y + (float)top.height * 0.5F;
        rounded_rect_options.fade_to[0] = (float)bottom.x + (float)bottom.width * 0.5F;
        rounded_rect_options.fade_to[1] = (float)bottom.y + (float)bottom.height * 0.5F;
      }
      fx_render_pass_add_rounded_rect(fx_pass, &rounded_rect_options);
    } else {
      fx_render_pass_add_rect(fx_pass, &rect_options);
    }
    break;
  case WLR_SCENE_NODE_BORDER:;
    struct wlr_scene_border* scene_border = wlr_scene_border_from_node(node);
    struct wlr_box border_clipped_region_box = scene_border->clipped_region.area;
    struct fx_corner_radii border_clipped_corners = scene_border->clipped_region.corners;
    struct fx_corner_radii border_seam_corners = scene_border->seam_corners;
    struct fx_corner_radii border_outer_corners = scene_border->outer_corners;

    border_clipped_region_box.x += x;
    border_clipped_region_box.y += y;
    transform_output_box(&border_clipped_region_box, data);
    fx_corner_radii_transform(node_transform, &border_clipped_corners);
    fx_corner_radii_transform(node_transform, &border_seam_corners);
    fx_corner_radii_transform(node_transform, &border_outer_corners);

    fx_render_pass_add_border(
        fx_pass,
        &(struct fx_render_border_options){
            .box = dst_box,
            .clip = &render_region,
            .clipped_region =
                {
                    .area = border_clipped_region_box,
                    .corners = fx_corner_radii_scale(border_clipped_corners, data->scale),
                },
            .seam_corners = fx_corner_radii_scale(border_seam_corners, data->scale),
            .outer_corners = fx_corner_radii_scale(border_outer_corners, data->scale),
            .inner_width = scene_border->inner_width * data->scale,
            .outer_width = scene_border->outer_width * data->scale,
            .inner_color =
                {
                    .r = scene_border->inner_color[0],
                    .g = scene_border->inner_color[1],
                    .b = scene_border->inner_color[2],
                    .a = scene_border->inner_color[3],
                },
            .outer_color = {
                .r = scene_border->outer_color[0],
                .g = scene_border->outer_color[1],
                .b = scene_border->outer_color[2],
                .a = scene_border->outer_color[3],
            },
        }
    );
    break;
  case WLR_SCENE_NODE_BUFFER:;
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);
    struct fx_corner_radii buffer_corners = scene_buffer->corners;

    if (scene_buffer->is_single_pixel_buffer
        && scene_buffer->transfer_function == 0
        && !scene_buffer->has_custom_primaries
        && scene_buffer->luminances.reference == 0.0f
        && scene_buffer->luminance_multiplier == 1.0f
        && !scene_buffer->absolute_luminance) {
      // Render the buffer as a rect, this is likely to be more efficient
      struct wlr_render_rect_options rect = {
          .box = dst_box,
          .color =
              {
                  .r = (float)scene_buffer->single_pixel_buffer_color[0] / (float)UINT32_MAX,
                  .g = (float)scene_buffer->single_pixel_buffer_color[1] / (float)UINT32_MAX,
                  .b = (float)scene_buffer->single_pixel_buffer_color[2] / (float)UINT32_MAX,
                  .a = (float)scene_buffer->single_pixel_buffer_color[3] / (float)UINT32_MAX * scene_buffer->opacity,
              },
          .clip = &render_region,
      };
      if (fx_corner_radii_is_empty(&buffer_corners)) {
        wlr_render_pass_add_rect(data->render_pass, &rect);
        break;
      }
      // The arcs sit on the corner box; the colour still fills the buffer's own box only.
      if (!wlr_box_empty(&scene_buffer->corner_box)) {
        pixman_region32_intersect_rect(
            &render_region, &render_region, dst_box.x, dst_box.y, dst_box.width, dst_box.height
        );
        rect.box = scene_buffer->corner_box;
        rect.box.x += x;
        rect.box.y += y;
        transform_output_box(&rect.box, data);
      }
      fx_corner_radii_transform(node_transform, &buffer_corners);
      fx_render_pass_add_rounded_rect(
          fx_pass,
          &(struct fx_render_rounded_rect_options){
              .base = rect,
              .corners = fx_corner_radii_scale(buffer_corners, data->scale),
          }
      );
      break;
    }

    struct wlr_texture* texture = scene_buffer_get_texture(scene_buffer, data->output->output->renderer);
    if (texture == NULL) {
      if (glass != NULL) {
        scene_entry_render(glass, data);
      }
      fx_pass->animation_failed = true;
      // Try again only what a later frame can import. A client's buffer gets its texture with a commit and a released
      // buffer never again, and either damages the output when it is replaced.
      if (scene_buffer->buffer != NULL && wlr_client_buffer_get(scene_buffer->buffer) == NULL) {
        scene_output_damage(data->output, &render_region);
      }
      break;
    }

    if (scene_buffer->has_perspective) {
      scene_buffer_render_perspective(fx_pass, scene_buffer, texture, x, y, data, &render_region);
      break;
    }

    enum wl_output_transform transform = wlr_output_transform_invert(scene_buffer->transform);
    transform = wlr_output_transform_compose(transform, data->transform);

    // A corner box lives in scene coordinates, so its radii follow the
    // output transform alone. Radii on the buffer's own quad follow the
    // buffer transform too.
    struct wlr_box corner_box = scene_buffer->corner_box;
    const bool has_corner_box = !wlr_box_empty(&corner_box);
    if (has_corner_box) {
      // Node relative -> Root relative
      corner_box.x += x;
      corner_box.y += y;
      transform_output_box(&corner_box, data);
      fx_corner_radii_transform(node_transform, &buffer_corners);
    } else {
      fx_corner_radii_transform(transform, &buffer_corners);
    }

    // Scene buffers use zero for unset colorimetry. Resolve that implicit
    // sRGB state before calling the strict named-primaries converter.
    enum wlr_color_named_primaries named_primaries = scene_buffer->primaries;
    if (named_primaries == 0) {
      named_primaries = WLR_COLOR_NAMED_PRIMARIES_SRGB;
    }
    struct wlr_color_primaries primaries;
    if (scene_buffer->has_custom_primaries) {
      primaries = scene_buffer->custom_primaries;
    } else {
      wlr_color_primaries_from_named(&primaries, named_primaries);
    }

    struct wlr_color_luminances src_lum, srgb_lum;
    enum wlr_color_transfer_function source_tf = scene_buffer->transfer_function;
    if (source_tf == 0) {
      source_tf = WLR_COLOR_TRANSFER_FUNCTION_SRGB;
    }
    wlr_color_transfer_function_get_default_luminance(source_tf, &src_lum);
    if (scene_buffer->luminances.reference > 0.0f) {
      src_lum = scene_buffer->luminances;
    }
    if (scene_buffer->luminances.reference == 0.0f
        && scene_buffer->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ
        && data->output->sdr_white_level > 0.0f) {
      src_lum.reference = data->output->sdr_white_level;
    }
    wlr_color_transfer_function_get_default_luminance(WLR_COLOR_TRANSFER_FUNCTION_SRGB, &srgb_lum);
    // Custom descriptions anchor their black at blend zero and reference white
    // at blend one. Keep the established default conversion for named content.
    float luminance_multiplier = scene_buffer->luminances.reference > 0.0f
        ? (src_lum.max - src_lum.min) / (src_lum.reference - src_lum.min)
        : get_luminance_multiplier(&src_lum, &srgb_lum);
    luminance_multiplier *= scene_buffer->luminance_multiplier;
    if (scene_buffer->absolute_luminance && data->hdr && data->output->sdr_white_level > 0.0f) {
      struct wlr_color_luminances pq_lum;
      wlr_color_transfer_function_get_default_luminance(WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ, &pq_lum);
      luminance_multiplier *= pq_lum.reference / data->output->sdr_white_level;
    }

    if (!wlr_fbox_empty(&scene_buffer->exact_box)) {
      const struct wlr_fbox exact = node_fbox_to_render(x, y, scene_buffer->exact_box, data);
      dst_box.x = (int)round(exact.x);
      dst_box.y = (int)round(exact.y);
      dst_box.width = (int)round(exact.x + exact.width) - dst_box.x;
      dst_box.height = (int)round(exact.y + exact.height) - dst_box.y;
    }

    // A destination extent is derived from logical edges, so it can differ
    // from the source extent by a fraction of a texel (a clip to XDG
    // geometry under fractional scale) or by one whole texel (a client that
    // renders at the exact output scale through wp_fractional_scale_v1).
    // Either one makes every fragment sample between two texels through
    // GL_LINEAR, which blurs subpixel-hinted text across the whole surface.
    // Snap the source box to integer texels, then adopt the destination
    // extent when it is within one texel, so sampling is exactly 1:1.
    //
    // The destination box itself is never resized to the buffer: it is the
    // compositor's layout geometry, and shrinking it uncovers a row of
    // pixels that no other node paints, such as the content hole punched
    // through a border.
    struct wlr_fbox src_box = scene_buffer->src_box;
    if (wlr_fbox_empty(&src_box)) {
      src_box.width = texture->width;
      src_box.height = texture->height;
    }
    const double src_x2 = src_box.x + src_box.width;
    const double src_y2 = src_box.y + src_box.height;

    // Whole texels the source region owns. Snapping outward would pull in a
    // texel the client painted for something else, which for a
    // client-side-decorated window is its transparent shadow margin: exactly
    // the line of background this avoids.
    struct wlr_fbox sample_box = {
        .x = ceil(src_box.x),
        .y = ceil(src_box.y),
        .width = floor(src_x2) - ceil(src_box.x),
        .height = floor(src_y2) - ceil(src_box.y),
    };
    if (sample_box.width < 1.0 || sample_box.height < 1.0) {
      sample_box = (struct wlr_fbox){0};
    }

    struct wlr_fbox snapped_src_box = {
        .x = round(src_box.x),
        .y = round(src_box.y),
        .width = round(src_x2) - round(src_box.x),
        .height = round(src_y2) - round(src_box.y),
    };

    // Destination extents in buffer axes: a rotated output swaps them.
    int src_dst_width = dst_box.width;
    int src_dst_height = dst_box.height;
    wlr_output_transform_coords(transform, &src_dst_width, &src_dst_height);
    // The part of that destination the source fills, in the same axes.
    struct wlr_box fill = {.width = src_dst_width, .height = src_dst_height};
    if (!wlr_box_empty(&scene_buffer->fill_box)) {
      fill = scene_buffer->fill_box;
      fill.x += x;
      fill.y += y;
      transform_output_box(&fill, data);
      fill.x -= dst_box.x;
      fill.y -= dst_box.y;
      wlr_box_transform(&fill, &fill, transform, dst_box.width, dst_box.height);
    }
    if (fill.width > 0 && fabs(snapped_src_box.width - fill.width) <= 1.0) {
      snapped_src_box.width = fill.width;
    }
    if (fill.height > 0 && fabs(snapped_src_box.height - fill.height) <= 1.0) {
      snapped_src_box.height = fill.height;
    }
    // Widen the source to the whole destination at the same scale: the samples past its edge repeat the edge texel.
    if (fill.width > 0 && fill.height > 0) {
      const double texels_x = snapped_src_box.width / fill.width;
      const double texels_y = snapped_src_box.height / fill.height;
      snapped_src_box.x -= fill.x * texels_x;
      snapped_src_box.y -= fill.y * texels_y;
      snapped_src_box.width = src_dst_width * texels_x;
      snapped_src_box.height = src_dst_height * texels_y;
    }

    // Adopting a one-texel-larger destination extent deliberately reaches
    // past the source region so that sampling stays exactly texel-centered
    // and the final row or column duplicates the edge texel. Whether that
    // duplication needs the shader's sampling clamp depends on where the
    // excursion lands: past the texture boundary, GL_CLAMP_TO_EDGE already
    // produces the duplicated texel, but past an interior crop edge the
    // neighboring texel belongs to the client's transparent shadow margin
    // and only the clamp keeps it out. Restrict the clamp variant to that
    // interior case; applied to every draw it has caused full-session
    // flicker and tearing on NVIDIA.
    bool crosses_crop_edge = false;
    if (!wlr_fbox_empty(&sample_box)) {
      crosses_crop_edge = (snapped_src_box.x < sample_box.x && sample_box.x > 0)
          || (snapped_src_box.y < sample_box.y && sample_box.y > 0)
          || (snapped_src_box.x + snapped_src_box.width > sample_box.x + sample_box.width
              && sample_box.x + sample_box.width < texture->width)
          || (snapped_src_box.y + snapped_src_box.height > sample_box.y + sample_box.height
              && sample_box.y + sample_box.height < texture->height);
    }
    if (!crosses_crop_edge) {
      sample_box = (struct wlr_fbox){0};
    }

    struct fx_render_texture_options tex_options = {
        .base =
            (struct wlr_render_texture_options){
                .texture = texture,
                .src_box = snapped_src_box,
                .dst_box = dst_box,
                .transform = transform,
                .clip = &render_region, // Render with the smaller region, clipping CSD
                .alpha = &scene_buffer->opacity,
                .filter_mode = scene_buffer->filter_mode,
                .blend_mode = !data->output->scene->calculate_visibility || !pixman_region32_empty(&opaque)
                    ? WLR_RENDER_BLEND_MODE_PREMULTIPLIED
                    : WLR_RENDER_BLEND_MODE_NONE,
                .transfer_function = scene_buffer->transfer_function,
                .primaries = &primaries,
                .color_encoding = scene_buffer->color_encoding,
                .color_range = scene_buffer->color_range,
                .luminance_multiplier = &luminance_multiplier,
                .wait_timeline = scene_buffer->wait_timeline,
                .wait_point = scene_buffer->wait_point,
            },
        .clip_box = has_corner_box ? &corner_box : &dst_box,
        .corners = fx_corner_radii_scale(buffer_corners, data->scale),
        .clipped_region = {0},
        .sample_box = sample_box,
        .luminances = scene_buffer->luminances.reference > 0.0f ? &scene_buffer->luminances : NULL,
        .map_hdr_to_sdr = !data->hdr
            && (source_tf == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ
                || scene_buffer->absolute_luminance
                || src_lum.max > src_lum.reference),
    };

    const float tint_alpha = data->optimized_source ? 0.0f : scene_buffer->tint[3];
    if (tint_alpha > 0.0f) {
      // tint_mix takes a straight colour and its weight.
      for (int i = 0; i < 3; i++) {
        tex_options.tint_mix[i] = scene_buffer->tint[i] / tint_alpha;
      }
      tex_options.tint_mix[3] = tint_alpha;
    }

    if (entry == data->fade_base) {
      struct fx_render_texture_options mixed = tex_options;
      mixed.base.clip = &data->fade_region;
      mixed.source_texture = data->fade_texture;
      mixed.source_mix = wlr_scene_buffer_from_node(data->entries->node)->opacity;
      fx_render_pass_add_texture(fx_pass, &mixed);
    }
    if (data->fade_base != NULL && (entry == data->fade_base || entry == data->entries)) {
      pixman_region32_subtract(&render_region, &render_region, &data->fade_region);
    }
    // A client may leave translucent texels in the area it declares opaque: Chrome's own tiles miss each other by part
    // of a pixel at a fractional scale. Its word counts, or what lies under the window shows there as a line.
    pixman_region32_t declared;
    pixman_region32_init(&declared);
    if (!scene_buffer->buffer_is_opaque && !scene_buffer->over_black) {
      declared_opaque_region(node, x, y, data, &declared);
      pixman_region32_intersect(&declared, &declared, &render_region);
      pixman_region32_subtract(&render_region, &render_region, &declared);
    }
    if (glass != NULL) {
      struct joined_window joined = {.options = &tex_options};
      pixman_region32_init(&joined.drawn);
      scene_entry_render_joined(glass, data, NULL, &joined);
      pixman_region32_subtract(&render_region, &render_region, &joined.drawn);
      pixman_region32_fini(&joined.drawn);
    }
    if (pixman_region32_not_empty(&declared)) {
      struct fx_render_texture_options solid = tex_options;
      solid.base.clip = &declared;
      solid.ignore_alpha = true;
      fx_render_pass_add_texture(fx_pass, &solid);
    }
    pixman_region32_fini(&declared);
    if (data->planes != NULL && entry == data->planes->window) {
      pixman_region32_t punch;
      pixman_region32_init(&punch);
      pixman_region32_intersect(&punch, &render_region, &data->planes->punch);
      if (pixman_region32_not_empty(&punch)) {
        struct fx_render_texture_options punch_options = tex_options;
        punch_options.base.clip = &punch;
        punch_options.ignore_alpha = true;
        punch_options.erase = true;
        fx_render_pass_add_texture(fx_pass, &punch_options);
      }
      pixman_region32_fini(&punch);
      pixman_region32_intersect(&render_region, &render_region, &data->planes->draw);
    }
    if (pixman_region32_not_empty(&render_region)) {
      fx_render_pass_add_texture(fx_pass, &tex_options);
    }

    struct wlr_scene_output_sample_event sample_event = {
        .output = data->output,
        .direct_scanout = false,
        .release_timeline = data->output->in_timeline,
        .release_point = data->output->in_point,
    };
    // A buffer on a plane already reported its scanout sample.
    if (!data->shadow_capture
        && !data->sampled_earlier
        && (data->planes == NULL || (entry != data->planes->window && entry != data->planes->primary))
        && data->backdrop_group == NULL
        && !workspace_repeated(entry->node, data)) {
      wl_signal_emit_mutable(&scene_buffer->events.output_sample, &sample_event);
    }

    if (entry->highlight_transparent_region) {
      wlr_render_pass_add_rect(
          data->render_pass,
          &(struct wlr_render_rect_options){
              .box = dst_box,
              .color = {.r = 0, .g = 0.3, .b = 0, .a = 0.3},
              .clip = &opaque,
          }
      );
    }
    break;
  case WLR_SCENE_NODE_SHADOW:;
    struct wlr_scene_shadow* scene_shadow = wlr_scene_shadow_from_node(node);

    struct wlr_box shadow_clipped_region_box = scene_shadow->clipped_region.area;
    struct fx_corner_radii shadow_clipped_corners = scene_shadow->clipped_region.corners;

    // Node relative -> Root relative
    shadow_clipped_region_box.x += x;
    shadow_clipped_region_box.y += y;

    transform_output_box(&shadow_clipped_region_box, data);
    fx_corner_radii_transform(node_transform, &shadow_clipped_corners);

    struct fx_render_box_shadow_options shadow_options = {
        .box = dst_box,
        .clipped_region =
            {
                .area = shadow_clipped_region_box,
                .corners = fx_corner_radii_scale(shadow_clipped_corners, data->scale),
            },
        .blur_sigma = scene_shadow->blur_sigma * data->scale,
        .corner_radius = scene_shadow->corner_radius * data->scale,
        .color =
            {
                .r = scene_shadow->color[0],
                .g = scene_shadow->color[1],
                .b = scene_shadow->color[2],
                .a = scene_shadow->color[3],
            },
        .clip = &render_region,
    };
    fx_render_pass_add_box_shadow(fx_pass, &shadow_options);
    break;
  case WLR_SCENE_NODE_OPTIMIZED_BLUR:;
    struct wlr_scene_optimized_blur* scene_blur = wlr_scene_optimized_blur_from_node(node);
    // Inside an animated layer the source is the picture drawn so far (fx_render_pass_begin_optimized_source), which
    // holds only what this frame repaints.
    const bool own_source = fx_pass->animation_depth == 0;
    if (scene_blur->settling && scene_blur->dirty && !own_source) {
      scene_blur->settling = false;
      scene_output_damage_whole(data->output);
      break;
    }
    // A cache rendered for another format, SDR curve or size holds nothing this frame can reuse.
    if (fx_pass->has_blur && fx_render_pass_optimized_blur_stale(fx_pass)) {
      scene_blur->dirty = true;
    }
    // A valid cache whose content or blur parameters changed (wallpaper, backdrop, scheme) needs a new blur only
    // where blur nodes sample it; a whole-output re-blur costs about 10 ms on a low-end GPU. The rest waits in pending
    // until glass shows over it or the output is still (wlr_scene_optimized_blur_settle).
    if (scene_blur->dirty
        && !scene_blur->settling
        && fx_pass->has_blur
        && fx_render_pass_optimized_blur_reusable(fx_pass)) {
      int blur_x, blur_y;
      if (wlr_scene_node_coords(node, &blur_x, &blur_y)) {
        pixman_region32_union_rect(&scene_blur->pending, &scene_blur->pending, blur_x, blur_y, scene_blur->width,
                                   scene_blur->height);
        scene_blur->dirty = false;
        // The whole-node mark kept this whole node visible; only the sampled part of pending needs that now.
        struct wlr_scene* stale_root = scene_node_get_root(node);
        pixman_region32_union_rect(&stale_root->blur_visibility_stale, &stale_root->blur_visibility_stale, blur_x,
                                   blur_y, scene_blur->width, scene_blur->height);
        if (blur_cache_debug()) {
          wlr_log(WLR_INFO, "blur cache whole mark kept as pending (cache reusable)");
        }
      }
    }
    // Re-render the optimized blur buffer when needed. Retry rendering
    // until there's a visible blur_node. A stale cache waits for a dirty mark.
    pixman_region32_t work;
    pixman_region32_init(&work);
    if (fx_pass->has_blur && is_scene_blur_enabled(&scene->blur_data) && optimized_blur_work(scene_blur, &work)) {
      const bool whole = scene_blur->dirty;
      // A partial render needs a valid cache; an invalid one waits for a whole-node mark.
      if (whole || !fx_render_pass_optimized_blur_stale(fx_pass)) {
        pixman_region32_t clip;
        pixman_region32_init(&clip);
        // Layout-coordinate parts of `work` that this frame's render region covers. The blocks ahead of the glass
        // show nowhere yet: they go into the cache without a repaint of the output.
        pixman_region32_t rendered, allowed;
        pixman_region32_init(&rendered);
        pixman_region32_init(&allowed);
        if (!whole) {
          if (own_source) {
            pixman_region32_copy(&allowed, &scene_blur->ahead);
          }
          pixman_region32_translate(&allowed, -data->logical.x, -data->logical.y);
          logical_to_buffer_coords(&allowed, data, true);
          pixman_region32_intersect_rect(&allowed, &allowed, 0, 0, fx_pass->buffer->buffer->width,
                                         fx_pass->buffer->buffer->height);
          pixman_region32_union(&allowed, &allowed, &render_region);
          int rects = 0;
          const pixman_box32_t* boxes = pixman_region32_rectangles(&work, &rects);
          for (int i = 0; i < rects; i++) {
            pixman_region32_t part;
            pixman_region32_init_rect(&part, boxes[i].x1, boxes[i].y1, boxes[i].x2 - boxes[i].x1, boxes[i].y2 - boxes[i].y1);
            pixman_region32_t buffer_part;
            pixman_region32_init(&buffer_part);
            pixman_region32_copy(&buffer_part, &part);
            pixman_region32_translate(&buffer_part, -data->logical.x, -data->logical.y);
            logical_to_buffer_coords(&buffer_part, data, true);
            // Rounding out reaches one pixel past the buffer edge, which no frame draws: it would stay pending forever
            // and re-render the cache every frame.
            pixman_region32_intersect_rect(&buffer_part, &buffer_part, 0, 0, fx_pass->buffer->buffer->width,
                                           fx_pass->buffer->buffer->height);
            pixman_region32_t uncovered;
            pixman_region32_init(&uncovered);
            pixman_region32_subtract(&uncovered, &buffer_part, &allowed);
            if (!pixman_region32_not_empty(&uncovered)) {
              pixman_region32_union(&rendered, &rendered, &part);
            }
            pixman_region32_intersect(&buffer_part, &buffer_part, &allowed);
            pixman_region32_union(&clip, &clip, &buffer_part);
            pixman_region32_fini(&uncovered);
            pixman_region32_fini(&buffer_part);
            pixman_region32_fini(&part);
          }
        }
        const float opacity = 1.0f;
        enum wl_output_transform transform = wlr_output_transform_invert(data->transform);
        transform = wlr_output_transform_compose(transform, data->transform);
        struct fx_render_blur_pass_options blur_options = {
            .tex_options =
                {.base =
                     {
                         .transform = transform,
                         .alpha = &opacity,
                         .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
                         .dst_box = dst_box,
                         .clip = whole ? NULL : &clip,
                     },
                 .clip_box = &dst_box,
                 .discard_transparent = false,
                 .clipped_region = {0}},
            .blur_data = &data->blur_data,
            .blur_strength = 1.0f,
        };
        bool result = false;
        if (pixman_region32_not_empty(&clip) || whole) {
          pixman_region32_t source_region;
          pixman_region32_init_rect(&source_region, 0, 0, fx_pass->buffer->buffer->width,
                                    fx_pass->buffer->buffer->height);
          if (!whole) {
            pixman_region32_t reach;
            pixman_region32_init(&reach);
            wlr_region_expand(&reach, &clip, blur_data_reach(&data->blur_data));
            pixman_region32_intersect(&source_region, &source_region, &reach);
            pixman_region32_fini(&reach);
          }
          blur_options.current_buffer = fx_render_pass_begin_optimized_source(fx_pass);
          // A part of a backdrop whose rest did not move to its new buffer is no backdrop.
          const bool lost = !whole && fx_render_pass_optimized_blur_lost(fx_pass);
          if (blur_options.current_buffer != NULL) {
            if (!lost) {
              render_optimized_source(entry, data, &source_region);
            }
            fx_render_pass_end_optimized_source(fx_pass);
          }
          pixman_region32_fini(&source_region);
          if (lost) {
            scene_blur->dirty = true;
            scene_output_damage_whole(data->output);
          } else {
            result = fx_render_pass_add_optimized_blur(fx_pass, &blur_options);
          }
        }
        if (blur_cache_debug()) {
          wlr_log(WLR_INFO, "blur cache render %s, animation depth %u, isolation %u, group %u: %s",
                  whole ? "whole" : "part", fx_pass->animation_depth, fx_pass->isolation_depth, fx_pass->group_depth,
                  result ? "stored" : "not stored");
          blur_cache_log_region("  work (layout)", &work);
          blur_cache_log_region("  clip (buffer)", &clip);
          blur_cache_log_region("  render region (buffer)", &render_region);
          blur_cache_log_region("  cache node visible (layout)", &node->visible);
          blur_cache_log_region("  pending before (layout)", &scene_blur->pending);
        }
        scene_blur->full_blur_due |= result;
        // Pixels that this frame did not draw stay pending.
        struct wlr_scene* scene_root = scene_node_get_root(node);
        if (result && whole) {
          scene_blur->dirty = false;
          pixman_region32_clear(&scene_blur->pending);
          pixman_region32_union(&scene_root->blur_visibility_stale, &scene_root->blur_visibility_stale, &work);
        } else if (result) {
          pixman_region32_subtract(&scene_blur->pending, &scene_blur->pending, &rendered);
          pixman_region32_clear(&scene_blur->ahead);
          pixman_region32_union(&scene_root->blur_visibility_stale, &scene_root->blur_visibility_stale, &rendered);
        }
        pixman_region32_fini(&rendered);
        pixman_region32_fini(&allowed);
        pixman_region32_fini(&clip);
      } else {
        // An invalid cache re-renders whole; the whole-node mark that made it invalid follows.
        if (blur_cache_debug()) {
          blur_cache_log_region("render skipped, cache invalid; pending dropped", &scene_blur->pending);
        }
        struct wlr_scene* stale_root = scene_node_get_root(node);
        pixman_region32_union(&stale_root->blur_visibility_stale, &stale_root->blur_visibility_stale, &work);
        pixman_region32_clear(&scene_blur->pending);
      }
    }
    pixman_region32_fini(&work);
    if (scene_blur->settling && fx_pass->has_blur) {
      scene_blur->settling = false;
      scene_blur->full_blur_due = false;
      fx_render_pass_store_full_blur(fx_pass, &data->blur_data);
    }
    break;
  case WLR_SCENE_NODE_BLUR:;
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    // A strength with no blur pass left draws nothing, unless the node is glass (fx_render_pass_add_blur).
    if (!blur_node_draws(blur, &data->blur_data)) {
      break;
    }

    struct wlr_texture* tex = NULL;
    struct wlr_scene_buffer* mask = wlr_scene_blur_get_transparency_mask_source(blur);

    enum wl_output_transform mask_transform = WL_OUTPUT_TRANSFORM_NORMAL;

    struct wlr_fbox mask_src_box = {0};
    if (mask != NULL) {
      tex = scene_buffer_get_texture(mask, data->output->output->renderer);
      mask_transform = wlr_output_transform_invert(mask->transform);
      mask_transform = wlr_output_transform_compose(mask_transform, data->transform);
      mask_src_box = mask->src_box;
    }
    if (blur->shape_spread > 0.0f && tex == NULL) {
      break;
    }
    struct wlr_scene_buffer* front = blur->shape_spread > 0.0f ? scene_blur_get_front(blur) : NULL;

    struct fx_corner_radii blur_corners = blur->corners;
    fx_corner_radii_transform(node_transform, &blur_corners);

    struct fx_render_blur_pass_options blur_options = {
        .tex_options =
            {
                .base =
                    (struct wlr_render_texture_options){
                        .texture = tex,
                        .src_box = mask_src_box,
                        .dst_box = dst_box,
                        .transform = mask_transform,
                        .clip = &render_region,
                        .alpha = &blur->alpha,
                        .filter_mode = WLR_SCALE_FILTER_BILINEAR,
                        .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
                        .color_encoding = mask != NULL ? mask->color_encoding : WLR_COLOR_ENCODING_NONE,
                        .color_range = mask != NULL ? mask->color_range : WLR_COLOR_RANGE_NONE,
                    },
                .clip_box = &dst_box,
                .corners = fx_corner_radii_scale(blur_corners, data->scale),
                .discard_transparent = false,
            },
        .use_optimized_blur = blur_samples_cache(blur),
        .fade_from_source = blur_draws_opaque(blur),
        .blur_data = &data->blur_data,
        .ignore_alpha = mask != NULL ? blur->ignore_alpha : 0.0f,
        .blur_strength = blur_node_strength(blur, &data->blur_data, data->scale),
        .blur_full_strength = blur->glass.on ? 0.0f : blur->full_strength,
        .glass = blur->glass,
        .shape_spread = blur->shape_spread * data->scale,
        .shape_thickness = blur->shape_thickness * data->scale,
        .shape_front = front != NULL ? scene_buffer_get_texture(front, data->output->output->renderer) : NULL,
        .shape_front_strength = blur->front_strength,
        // A quarter turn of the output puts the screen's vertical on the render x axis.
        .glass_up = {data->transform % 2 == 1 ? 1.0f : 0.0f, data->transform % 2 == 1 ? 0.0f : 1.0f},
        .liquid = blur->liquid,
        .rim = blur->rim,
        .lens = blur->lens,
        .tint_mix = {blur->tint_mix[0], blur->tint_mix[1], blur->tint_mix[2], blur->tint_mix[3]},
        .liquid_box =
            wlr_box_empty(&blur->liquid_box)
                ? (struct wlr_box){0}
                : node_box_to_render(node, x, y, blur->liquid_box, data),
        .liquid_radius = blur->liquid_radius * data->scale,
        .liquid_rotation = blur->liquid_exact.width > 0.0 ? rotation_to_render(blur->liquid_rotation, data) : 0.0f,
        .flare_across = blur->flare_across,
        .liquid_scale = data->scale * blur->content_scale,
        .content = window != NULL ? window->options : NULL,
        .content_drawn = window != NULL ? &window->drawn : NULL,
    };
    if (blur->glass.on) {
      blur_options.liquid = blur_options.rim = blur_options.lens = blur_options.tint_mix[3] = 0.0f;
    }
    if (blur->liquid_exact.width > 0.0 && !wlr_box_empty(&blur_options.liquid_box)) {
      // Without corners of its own, or filling the quad, the quad is clipped only by the exact outline: a shape that
      // lands on whole pixels keeps its radius instead of the quad's corners.
      blur_options.liquid_exact_clip = blur_options.liquid_rotation == 0.0f && blur->liquid_radius > 0.0f
          && (fx_corner_radii_is_empty(&blur->corners) || wlr_box_equal(&blur_options.liquid_box, &dst_box));
      const struct wlr_box* box = &blur_options.liquid_box;
      const struct wlr_fbox exact = node_fbox_to_render(x, y, blur->liquid_exact, data);
      blur_options.liquid_frac[0] = (float)(exact.x - box->x);
      blur_options.liquid_frac[1] = (float)(exact.y - box->y);
      blur_options.liquid_frac[2] = (float)(exact.width - box->width);
      blur_options.liquid_frac[3] = (float)(exact.height - box->height);
    }
    blur_options.merge.count = blur->liquid_merge.count;
    blur_options.merge.reach = (float)blur->liquid_merge.reach * data->scale;
    for (int i = 0; i < blur->liquid_merge.count; i++) {
      blur_options.merge.boxes[i] = node_fbox_to_render(x, y, blur->liquid_merge.boxes[i], data);
      blur_options.merge.radii[i] = blur->liquid_merge.radii[i] * data->scale;
    }
    if (data->output->glass_light.reach > 0.0f) {
      struct wlr_box light = {
          .x = (int)lround(data->output->glass_light.x) - data->logical.x,
          .y = (int)lround(data->output->glass_light.y) - data->logical.y,
      };
      transform_output_box(&light, data);
      blur_options.light[0] = (float)light.x;
      blur_options.light[1] = (float)light.y;
      blur_options.light[2] = data->output->glass_light.reach * data->scale;
      blur_options.light[3] = data->output->glass_light.strength;
    }
    pixman_region32_t probe_changed;
    pixman_region32_init(&probe_changed);
    if (blur->backdrop_sampling) {
      struct wlr_renderer* renderer = data->output->output->renderer;
      if (blur->backdrop_probe != NULL && fx_backdrop_probe_renderer(blur->backdrop_probe) != renderer) {
        fx_backdrop_probe_destroy(blur->backdrop_probe);
        blur->backdrop_probe = NULL;
      }
      if (blur->backdrop_probe == NULL) {
        blur->backdrop_probe = fx_backdrop_probe_create(renderer);
        fx_backdrop_probe_set_long(blur->backdrop_probe, blur->probe_long);
      }
      blur_options.backdrop_probe = blur->backdrop_probe;
      blur_options.probe_only = blur->probe_only;
      // A window can reach past the output or lie partly under another: the probe reads only the part shown here.
      // A rotated shape's bounds reach past it: its probe reads the largest upright box inside it.
      const struct wlr_box glass_box = blur_options.liquid_rotation != 0.0f
          ? rotated_inner_box(node_fbox_to_render(x, y, blur->liquid_exact, data), blur_options.liquid_rotation)
          : wlr_box_empty(&blur_options.liquid_box) ? dst_box
                                                     : blur_options.liquid_box;
      pixman_region32_t shown;
      pixman_region32_init(&shown);
      pixman_region32_copy(&shown, &node->visible);
      pixman_region32_translate(&shown, -data->logical.x, -data->logical.y);
      logical_to_buffer_coords(&shown, data, false);
      pixman_region32_intersect_rect(&shown, &shown, glass_box.x, glass_box.y, glass_box.width, glass_box.height);
      pixman_region32_intersect_rect(&shown, &shown, 0, 0, data->trans_width, data->trans_height);
      const pixman_box32_t* extents = pixman_region32_extents(&shown);
      blur_options.probe_box = (struct wlr_box){
          extents->x1, extents->y1, extents->x2 - extents->x1, extents->y2 - extents->y1,
      };
      pixman_region32_t same;
      pixman_region32_init(&same);
      pixman_region32_subtract(&same, &shown, &data->output->pending_backdrop_damage);
      blur_options.probe_change = fx_pass->needs_full_damage || pixman_region32_empty(&same) ? FX_BACKDROP_CHANGED
          : pixman_region32_equal(&same, &shown)                                             ? FX_BACKDROP_SAME
                                                 : FX_BACKDROP_CHANGED_PARTLY;
      pixman_region32_fini(&same);
      pixman_region32_intersect(&probe_changed, &shown, &data->output->pending_backdrop_damage);
      blur_options.probe_changed = &probe_changed;
      pixman_region32_subtract(&shown, &shown, &data->damage);
      blur_options.probe_redrawn = !pixman_region32_not_empty(&shown);
      pixman_region32_fini(&shown);
    }
    fx_render_pass_add_blur(fx_pass, &blur_options);
    pixman_region32_fini(&probe_changed);
    break;
  }

  pixman_region32_fini(&opaque);
  pixman_region32_fini(&render_region);
}

static bool node_belongs_to(struct wlr_scene_node* node, struct wlr_scene_node* ancestor) {
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    if (node == ancestor) {
      return true;
    }
  }
  return false;
}

static struct scene_animation*
outer_animation(struct wlr_scene_node* node, struct wlr_scene_node* stop, const struct render_data* data) {
  if (data->effects == NULL || wl_list_empty(&data->effects->animations)) {
    return NULL;
  }
  const struct fx_renderer* renderer = fx_get_render_pass(data->render_pass)->buffer->renderer;
  struct scene_animation* outer = NULL;
  for (; node != NULL && node != stop; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_animation* animation = scene_animation_get(node);
    if (animation == NULL) {
      continue;
    }
    for (unsigned i = 0; i < FX_ANIMATION_SLOTS; i++) {
      if (animation->shaders[i] != NULL && animation->shaders[i]->renderer == renderer) {
        outer = animation;
        break;
      }
    }
  }
  return outer;
}

// The flat render list retains subtree order. Capture contiguous descendants
// once, recursively resolving their own effects before compositing the group.
static void render_animated_range(
    struct render_list_entry* entries, int high, int low, struct wlr_scene_node* stop, const struct render_data* data
);

static bool render_animation_shadow(struct render_list_entry* entry, const struct render_data* data) {
  struct animation_shadow* shadow = animation_shadow_get(entry->node);
  if (shadow == NULL || shadow->source == NULL || data->shadow_capture) {
    return false;
  }
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  struct wlr_scene_node* source = shadow->source;
  struct wlr_scene_node* stop = source->parent != NULL ? &source->parent->node : NULL;
  // Ancestor (workspace/overview) shaders already enclose both window and
  // shadow. Capture only the window's own effects, never those ancestors twice.
  // Shape-preserving effects leave the analytic shadow correct as it is.
  bool animated = false;
  if (data->effects == NULL) {
    return false;
  }
  struct scene_animation* effect;
  wl_list_for_each(effect, &data->effects->animations, link) {
    if (!node_belongs_to(effect->node, source)) {
      continue;
    }
    for (unsigned i = 0; i < FX_ANIMATION_SLOTS && !animated; i++) {
      const struct fx_effect_shader* shader = effect->shaders[i];
      animated = shader != NULL && shader->renderer == pass->buffer->renderer && !shader->shape_preserving;
    }
    if (animated) {
      break;
    }
  }
  if (!animated) {
    return false;
  }
  int high = -1, low = 0;
  for (int i = 0; i < data->entry_count; i++) {
    if (node_belongs_to(data->entries[i].node, source)) {
      if (high < 0) {
        low = i;
      }
      high = i;
    }
  }
  if (high < 0) {
    return true;
  }
  if (!fx_render_pass_begin_animation(pass)) {
    return false;
  }
  struct render_data capture = *data;
  capture.shadow_capture = true;
  render_animated_range(data->entries, high, low, stop, &capture);
  pixman_region32_t clip;
  pixman_region32_init(&clip);
  pixman_region32_copy(&clip, &entry->node->visible);
  pixman_region32_translate(&clip, -data->logical.x, -data->logical.y);
  logical_to_buffer_coords(&clip, data, true);
  pixman_region32_intersect(&clip, &clip, &data->damage);
  struct wlr_scene_shadow* node = shadow->shadow;
  struct wlr_box origin = {.width = 1, .height = 1};
  struct wlr_box offset = {
      .x = node->blur_sigma - node->clipped_region.area.x,
      .y = node->blur_sigma - node->clipped_region.area.y,
      .width = 1,
      .height = 1,
  };
  transform_output_box(&origin, data);
  transform_output_box(&offset, data);
  bool rendered = fx_render_pass_end_animation_shadow(
      pass, node->blur_sigma * data->scale, offset.x - origin.x, offset.y - origin.y, shadow->color, &clip
  );
  pixman_region32_fini(&clip);
  return rendered;
}

// The border node a border slot composites: the node itself, or the single
// enabled border child of a tree (a view's border tree). `hole` comes back in
// logical coordinates relative to the extents' origin (the animated node's bounds).
static bool scene_border_geometry(
    struct wlr_scene_node* node, int lx, int ly, const pixman_box32_t* extents, struct fx_effect_geometry* geometry
) {
  struct wlr_scene_border* border = NULL;
  int bx = lx, by = ly;
  if (node->type == WLR_SCENE_NODE_BORDER) {
    border = wlr_scene_border_from_node(node);
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
      if (child->enabled && child->type == WLR_SCENE_NODE_BORDER) {
        if (border != NULL) {
          return false;
        }
        border = wlr_scene_border_from_node(child);
        bx = lx + child->x;
        by = ly + child->y;
      }
    }
  }
  if (border == NULL) {
    return false;
  }
  geometry->hole = border->clipped_region.area;
  geometry->hole.x += bx - extents->x1;
  geometry->hole.y += by - extents->y1;
  geometry->radius[0] = border->clipped_region.corners.top_left;
  geometry->radius[1] = border->clipped_region.corners.top_right;
  geometry->radius[2] = border->clipped_region.corners.bottom_right;
  geometry->radius[3] = border->clipped_region.corners.bottom_left;
  return true;
}

static bool region_touches_box(const pixman_region32_t* region, const struct wlr_box* box) {
  const pixman_box32_t rect = {.x1 = box->x, .y1 = box->y, .x2 = box->x + box->width, .y2 = box->y + box->height};
  return pixman_region32_contains_rectangle(region, &rect) != PIXMAN_REGION_OUT;
}

// The in-place mask's corner radii: a rect's or buffer's own, or a tree's
// first enabled buffer (the toplevel surface). When that buffer has a corner
// box (its content inside client-side margins), `box` receives it in layout
// coordinates; otherwise `box` is empty.
static bool in_place_shape(struct wlr_scene_node* node, int lx, int ly, float corners[4], struct wlr_box* box) {
  *box = (struct wlr_box){0};
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    struct wlr_scene_node* surface = NULL;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
      if (child->enabled && child->type == WLR_SCENE_NODE_BUFFER) {
        surface = child;
        break;
      }
    }
    if (surface == NULL) {
      return false;
    }
    node = surface;
    lx += surface->x;
    ly += surface->y;
  }
  const struct fx_corner_radii* radii = NULL;
  if (node->type == WLR_SCENE_NODE_RECT) {
    radii = &wlr_scene_rect_from_node(node)->corners;
  } else if (node->type == WLR_SCENE_NODE_BUFFER) {
    const struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
    radii = &buffer->corners;
    if (!wlr_box_empty(&buffer->corner_box)) {
      *box = buffer->corner_box;
      box->x += lx;
      box->y += ly;
    }
  }
  if (radii == NULL) {
    return false;
  }
  corners[0] = radii->top_left;
  corners[1] = radii->top_right;
  corners[2] = radii->bottom_right;
  corners[3] = radii->bottom_left;
  return true;
}

// Runs the node's in-place slots over what its subtree has drawn into the
// current target, within its corner box when it has one. Nothing runs when
// `clip` misses that rectangle, so feedback history carries over.
static void render_in_place_slots(
    struct scene_animation* animation, const struct render_data* data, int lx, int ly, const struct wlr_box* box,
    const struct wlr_box* logical_box, const pixman_region32_t* clip
) {
  if ((data->effect_capture && !data->capture_keeps_effects) || !animation->in_place) {
    return;
  }
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  float corners[4];
  const float* corner_radius = NULL;
  struct wlr_box shape_box = *box;
  struct wlr_box shape_logical = *logical_box;
  bool shape_known = false;
  for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
    struct fx_effect_shader* shader = animation->shaders[slot];
    if (!fx_slot_in_place(slot) || shader == NULL || shader->renderer != pass->buffer->renderer) {
      continue;
    }
    if (!shape_known) {
      struct wlr_box corner_box;
      corner_radius = in_place_shape(animation->node, lx, ly, corners, &corner_box) ? corners : NULL;
      if (!wlr_box_empty(&corner_box)) {
        corner_box.x -= data->logical.x;
        corner_box.y -= data->logical.y;
        // The node bounds can cut edges off the corner box (a client buffer lagging a resize);
        // the scene draws those edges square, so zero the radius of every corner they touch.
        if (corner_radius != NULL) {
          if (corner_box.x < logical_box->x) {
            corners[0] = corners[3] = 0;
          }
          if (corner_box.y < logical_box->y) {
            corners[0] = corners[1] = 0;
          }
          if (corner_box.x + corner_box.width > logical_box->x + logical_box->width) {
            corners[1] = corners[2] = 0;
          }
          if (corner_box.y + corner_box.height > logical_box->y + logical_box->height) {
            corners[2] = corners[3] = 0;
          }
        }
        if (!wlr_box_intersection(&shape_logical, &corner_box, logical_box)) {
          return;
        }
        shape_box = shape_logical;
        transform_output_box(&shape_box, data);
      }
      if (!region_touches_box(clip, &shape_box)) {
        return;
      }
      shape_known = true;
    }
    const struct fx_effect_composite composite = {
        .shader = shader,
        .parameters = &animation->parameters[slot],
        .audio = data->audio,
        .box = shape_box,
        .logical_box = shape_logical,
        .transform = data->transform,
        .expand = 0,
        .capture_clip = clip,
        .output_clip = clip,
        .history = &animation->histories[slot],
        .output = data->output->output,
        .update_history =
            !data->shadow_capture && data->backdrop_group == NULL && !workspace_repeated(animation->node, data),
        .role = data->effect_capture ? 1 : 0,
        .corner_radius = corner_radius,
    };
    fx_render_pass_effect_in_place(pass, &composite);
  }
}

static bool
persistent_effect_box(struct scene_animation* animation, const struct render_data* data, struct wlr_box* box);

// Whether this frame's damage, within `clip` when set, reaches a persistent effect's drawn box.
static bool persistent_effect_damaged(
    struct scene_animation* animation, const struct render_data* data, const pixman_region32_t* clip
) {
  struct wlr_box box;
  if (!persistent_effect_box(animation, data, &box)) {
    return false;
  }
  pixman_region32_t damage;
  pixman_region32_init(&damage);
  pixman_region32_intersect_rect(&damage, &data->damage, box.x, box.y, box.width, box.height);
  if (clip != NULL) {
    pixman_region32_intersect(&damage, &damage, clip);
  }
  bool damaged = pixman_region32_not_empty(&damage);
  pixman_region32_fini(&damage);
  return damaged;
}

static void render_background(
    struct wlr_render_pass* render_pass, const struct wlr_scene* scene, const struct wlr_buffer* buffer,
    const pixman_region32_t* clip, enum wlr_render_blend_mode blend_mode
);

// A live blur node fx_render_pass_add_blur can composite from a shared blur: it blurs what is under it now (no cache)
// and keeps a blur pass at its strength. Its backdrop probe reads the shared blur.
static bool blur_entry_shareable(
    const struct render_list_entry* entry, struct wlr_scene_node* stop, const struct render_data* data
) {
  if (entry->node->type != WLR_SCENE_NODE_BLUR || data->shadow_capture
      || (data->hide_excluded && wlr_scene_node_capture_excluded(entry->node))
      || excluded_from_backdrop(entry->node, data->backdrop_group)
      || excluded_from_backdrop(entry->node, data->workspace_group)
      || outer_animation(entry->node, stop, data) != NULL) {
    return false;
  }
  const struct wlr_scene_blur* blur = wlr_scene_blur_from_node(entry->node);
  if (blur_samples_cache(blur)) {
    return false;
  }
  const struct blur_data applied =
      blur_data_apply_strength(&data->blur_data, blur_node_strength(blur, &data->blur_data, data->scale));
  return is_scene_blur_enabled(&applied);
}

// Initializes `flat` to the face of a role-glass entry that reads its backdrop straight behind it (fx_glass_flat, buffer
// px), empty when its outline is not a plain rounded rectangle, and sets `box` to its node box. False, with `flat`
// empty, for any other entry.
static bool entry_glass_flat(
    const struct render_list_entry* entry, const struct render_data* data, pixman_region32_t* flat, struct wlr_box* box
) {
  struct wlr_scene_blur* blur =
      entry->node->type == WLR_SCENE_NODE_BLUR ? wlr_scene_blur_from_node(entry->node) : NULL;
  if (blur == NULL || !blur->glass.on) {
    pixman_region32_init(flat);
    return false;
  }
  const int x = entry->x - data->logical.x;
  const int y = entry->y - data->logical.y;
  *box = (struct wlr_box){.x = x, .y = y};
  scene_node_get_size(entry->node, &box->width, &box->height);
  transform_output_box(box, data);
  const struct fx_corner_radii* c = &blur->corners;
  const bool flared = c->top_left < 0 || c->top_right < 0 || c->bottom_left < 0 || c->bottom_right < 0;
  if (flared || blur->liquid_merge.count > 0 || blur->liquid_rotation != 0.0f || blur->shape_spread > 0.0f) {
    pixman_region32_init(flat);
    return true;
  }
  const bool shaped = !wlr_box_empty(&blur->liquid_box);
  const struct wlr_box shape = shaped ? node_box_to_render(entry->node, x, y, blur->liquid_box, data) : *box;
  const float radius =
      shaped ? blur->liquid_radius : fmaxf(fmaxf(c->top_left, c->top_right), fmaxf(c->bottom_left, c->bottom_right));
  fx_glass_flat(flat, &blur->glass, &shape, radius * data->scale, data->scale * blur->content_scale);
  return true;
}

// Live blur nodes drawn one after another blur their backdrop once, together. Starts the shared blur for the run
// beginning at entries[i] and returns the index of its last entry, or -1 when it holds fewer than two nodes.
static int begin_shared_blur_run(
    struct render_list_entry* entries, int i, int low, struct wlr_scene_node* stop, const struct render_data* data
) {
  // ANDROMEDA_SHARED_BLUR=0 blurs each node on its own, for A/B runs.
  static int enabled = -1;
  if (enabled < 0) {
    const char* env = getenv("ANDROMEDA_SHARED_BLUR");
    enabled = env == NULL || strcmp(env, "0") != 0;
  }
  if (!enabled || !blur_entry_shareable(&entries[i], stop, data)) {
    return -1;
  }
  const struct blur_data* scene_data = &data->blur_data;
  const float strength = blur_node_strength(wlr_scene_blur_from_node(entries[i].node), scene_data, data->scale);
  // Role glass reads an ungraded blur, so it shares only with role glass.
  const bool glass = wlr_scene_blur_from_node(entries[i].node)->glass.on;
  struct blur_data shared_data = glass ? blur_data_ungraded(scene_data) : *scene_data;
  int end = i;
  while (end > low && blur_entry_shareable(&entries[end - 1], stop, data)
         && wlr_scene_blur_from_node(entries[end - 1].node)->glass.on == glass
         && blur_node_strength(wlr_scene_blur_from_node(entries[end - 1].node), scene_data, data->scale) == strength) {
    end--;
  }
  if (end == i) {
    return -1;
  }
  pixman_region32_t clip, lens;
  pixman_region32_init(&clip);
  pixman_region32_init(&lens);
  for (int k = i; k >= end; k--) {
    pixman_region32_t region;
    pixman_region32_init(&region);
    entry_render_region(&entries[k], data, &region);
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(entries[k].node);
    const int node_x = entries[k].x - data->logical.x;
    const int node_y = entries[k].y - data->logical.y;
    struct wlr_box box = {.x = node_x, .y = node_y};
    scene_node_get_size(entries[k].node, &box.width, &box.height);
    transform_output_box(&box, data);
    // A blurred bezel reflects at its shape's edge, so the run blurs only the shapes; the sharp lens copy reads the
    // liquid box and the lens reach, as fx_render_pass_add_blur's own copy does.
    if (blur->glass.on) {
      pixman_region32_t flat;
      entry_glass_flat(&entries[k], data, &flat, &box);
      fx_glass_expand_reads(&region, &flat, scene_blur_lens_reach(blur, data->scale), &box);
      pixman_region32_fini(&flat);
    } else if (blur->lens > 0.0f && blur_node_is_glass(blur) && pixman_region32_not_empty(&region)) {
      if (!wlr_box_empty(&blur->liquid_box)) {
        box = node_box_to_render(entries[k].node, node_x, node_y, blur->liquid_box, data);
      }
      const int reach = fx_lens_reach(fminf((float)box.width, (float)box.height), blur->liquid, blur->lens,
                                      data->scale * blur->content_scale);
      pixman_region32_union_rect(&lens, &lens, box.x - reach, box.y - reach, box.width + 2 * reach,
                                 box.height + 2 * reach);
    }
    pixman_region32_union(&clip, &clip, &region);
    pixman_region32_fini(&region);
  }
  const bool shared = pixman_region32_not_empty(&clip)
      && fx_render_pass_begin_shared_blur(
                          fx_get_render_pass(data->render_pass), &clip, &shared_data, strength, &lens
      );
  pixman_region32_fini(&clip);
  pixman_region32_fini(&lens);
  return shared ? end : -1;
}

// Whether the entry drawn after the glass entries[i] is a window that one draw can make with it: the glass then draws
// from the window's entry. Glass over live content is a chain of its own passes and stays apart.
static bool glass_joins_window(
    struct render_list_entry* entries, int i, int low, struct wlr_scene_node* stop, const struct render_data* data
) {
  if (i <= low
      || entries[i].node->type != WLR_SCENE_NODE_BLUR
      || entries[i - 1].node->type != WLR_SCENE_NODE_BUFFER
      || data->shadow_capture
      || data->fade_base != NULL
      || data->faded_entry != NULL
      || (data->planes != NULL
          && (&entries[i - 1] == data->planes->window || &entries[i - 1] == data->planes->primary))) {
    return false;
  }
  struct wlr_scene_blur* glass = wlr_scene_blur_from_node(entries[i].node);
  struct wlr_scene_buffer* window = wlr_scene_buffer_from_node(entries[i - 1].node);
  if (!blur_samples_cache(glass)
      || glass->glass.on
      || glass->probe_only
      || glass->fade_from_source
      || !wlr_scene_buffer_joins_glass(window, data->output)
      || window->has_perspective
      || excluded_from_backdrop(entries[i - 1].node, data->backdrop_group)
      || excluded_from_backdrop(entries[i - 1].node, data->workspace_group)
      || (data->hide_excluded && wlr_scene_node_capture_excluded(entries[i - 1].node))
      || outer_animation(entries[i - 1].node, stop, data) != NULL) {
    return false;
  }
  pixman_region32_t region;
  pixman_region32_init(&region);
  entry_render_region(&entries[i - 1], data, &region);
  const bool draws = pixman_region32_not_empty(&region);
  pixman_region32_fini(&region);
  return draws;
}

// Most corner tiles together, in px: four corners of a 64 px radius.
#define CORNER_TILES_MAX_PX (4 * 64 * 64)

// Finds what this frame does with the corner tiles, once its damage is known.
static void prepare_corner_tiles(struct render_data* data, bool plain) {
  // ANDROMEDA_CORNER_TILES=0 draws everything under the corners anew, for A/B runs.
  static int enabled = -1;
  if (enabled < 0) {
    const char* env = getenv("ANDROMEDA_CORNER_TILES");
    enabled = env == NULL || strcmp(env, "0") != 0;
  }
  struct wlr_scene_output* output = data->output;
  const struct wlr_scene_buffer* window = output->corners.window;
  if (!enabled || window == NULL) {
    return;
  }
  int at = -1;
  for (int i = 0; plain && i < data->entry_count && at < 0; i++) {
    at = data->entries[i].node == &window->node ? i : -1;
  }
  pixman_region32_t region;
  pixman_region32_init(&region);
  if (at >= 0 && !window->has_content_region && !window->has_perspective
      && outer_animation(data->entries[at].node, NULL, data) == NULL) {
    pixman_region32_copy(&region, &window->node.visible);
    pixman_region32_translate(&region, -data->logical.x, -data->logical.y);
    logical_to_buffer_coords(&region, data, false);
    pixman_region32_intersect_rect(
        &region, &region, 0, 0, output->output->width, output->output->height
    );
    pixman_region32_t opaque;
    pixman_region32_init(&opaque);
    declared_opaque_region(
        data->entries[at].node, data->entries[at].x - data->logical.x, data->entries[at].y - data->logical.y, data,
        &opaque
    );
    pixman_region32_subtract(&region, &region, &opaque);
    pixman_region32_fini(&opaque);
  }
  int count = 0;
  int64_t area = 0;
  const pixman_box32_t* boxes = pixman_region32_rectangles(&region, &count);
  for (int i = 0; i < count; i++) {
    area += (int64_t)(boxes[i].x2 - boxes[i].x1) * (boxes[i].y2 - boxes[i].y1);
  }
  const bool fits = area > 0 && area <= CORNER_TILES_MAX_PX && count <= 16;

  pixman_region32_t touched;
  pixman_region32_init(&touched);
  pixman_region32_intersect(&touched, &region, &output->corners.changed);
  const bool same = fits && pixman_region32_empty(&touched) && pixman_region32_equal(&region, &output->corners.region);
  pixman_region32_clear(&output->corners.changed);
  pixman_region32_copy(&output->corners.region, &region);
  if (!same) {
    scene_output_drop_corner_tiles(output);
    output->corners.content_frames = 0;
  } else if (output->corners.content_frames < 2) {
    output->corners.content_frames++;
  }

  // Only a frame that draws all of them can save them, and only one that reaches them needs them.
  pixman_region32_intersect(&touched, &region, &data->damage);
  const bool whole = pixman_region32_equal(&touched, &region);
  bool kept = output->corners.tiles != NULL && pixman_region32_not_empty(&touched);
  for (int i = at + 1; kept && i < data->entry_count; i++) {
    struct wlr_scene_node* node = data->entries[i].node;
    if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
      kept = !optimized_blur_needs_render(wlr_scene_optimized_blur_from_node(node));
    } else if (node->type == WLR_SCENE_NODE_BLUR && !blur_samples_cache(wlr_scene_blur_from_node(node))) {
      // A live blur that still draws beside the corners reads what lies under them from the picture.
      pixman_region32_t draws;
      pixman_region32_init(&draws);
      entry_render_region(&data->entries[i], data, &draws);
      pixman_region32_subtract(&draws, &draws, &region);
      kept = pixman_region32_empty(&draws);
      pixman_region32_fini(&draws);
    }
  }
  if (kept || (output->corners.tiles == NULL && same && whole && output->corners.content_frames == 2)) {
    data->corner_entry = &data->entries[at];
    data->corners_kept = kept;
  }
  pixman_region32_fini(&touched);
  pixman_region32_fini(&region);
}

// The walk has drawn everything under the window.
static void render_corner_tiles(const struct render_data* data) {
  struct wlr_scene_output* output = data->output;
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  if (data->corners_kept) {
    fx_render_pass_draw_tiles(pass, output->corners.tiles, &output->corners.region, &data->damage);
  } else if (fx_render_pass_save_tiles(pass, &output->corners.tiles, &output->corners.region)) {
    wl_signal_add(&output->corners.tiles->renderer->events.destroy, &output->corners.renderer_destroy);
  }
}

static void render_animated_range(
    struct render_list_entry* entries, int high, int low, struct wlr_scene_node* stop, const struct render_data* data
) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  int shared_end = -1;
  struct render_list_entry* glass = NULL;
  for (int i = high; i >= low;) {
    if (excluded_from_backdrop(entries[i].node, data->backdrop_group)
        || excluded_from_backdrop(entries[i].node, data->workspace_group)
        || (data->hide_excluded && wlr_scene_node_capture_excluded(entries[i].node))) {
      i--;
      continue;
    }
    struct scene_animation* animation = outer_animation(entries[i].node, stop, data);
    if (animation == NULL) {
      if (shared_end < 0) {
        shared_end = begin_shared_blur_run(entries, i, low, stop, data);
      }
      if (shared_end < 0 && glass_joins_window(entries, i, low, stop, data)) {
        glass = &entries[i];
        i--;
        continue;
      }
      if (&entries[i] == data->corner_entry && (data->corners_kept || glass == NULL)
          && !data->optimized_source && !data->shadow_capture && data->backdrop_group == NULL) {
        render_corner_tiles(data);
      }
      if (entries[i].node->type != WLR_SCENE_NODE_SHADOW || !render_animation_shadow(&entries[i], data)) {
        scene_entry_render_joined(&entries[i], data, glass, NULL);
      }
      glass = NULL;
      if (i == shared_end) {
        fx_render_pass_end_shared_blur(pass);
        shared_end = -1;
      }
      i--;
      continue;
    }
    int end = i;
    while (end > low && node_belongs_to(entries[end - 1].node, animation->node)) {
      end--;
    }
    int lx, ly;
    wlr_scene_node_coords(animation->node, &lx, &ly);
    // Keep off-output pixels until after deformation: they can bend back on screen.
    if (!data->full_capture && animation->shaders[FX_SLOT_DRAG] != NULL) {
      pixman_region32_t bounds;
      pixman_region32_init(&bounds);
      scene_node_bounds(animation->node, lx, ly, &bounds);
      wlr_region_expand(&bounds, &bounds, scene_node_drawn_expand(animation->node));
      pixman_region32_translate(&bounds, -data->logical.x, -data->logical.y);
      logical_to_buffer_coords(&bounds, data, true);
      const pixman_box32_t* extents = pixman_region32_extents(&bounds);
      struct wlr_box capture_box = {
          .x = extents->x1,
          .y = extents->y1,
          .width = extents->x2 - extents->x1,
          .height = extents->y2 - extents->y1,
      };
      const struct wlr_box target = {.width = pass->buffer->buffer->width, .height = pass->buffer->buffer->height};
      const bool needs_capture = !wlr_box_empty(&capture_box) && !wlr_box_contains_box(&target, &capture_box);
      pixman_region32_fini(&bounds);
      // Reuse the allocation across small changes in the spring's margin.
      capture_box.width = (capture_box.width + 127) / 128 * 128;
      capture_box.height = (capture_box.height + 127) / 128 * 128;
      if (needs_capture && fx_render_pass_begin_capture(pass, &capture_box)) {
        struct render_data capture = *data;
        capture.capture_x -= capture_box.x;
        capture.capture_y -= capture_box.y;
        capture.full_capture = true;
        pixman_region32_init_rect(&capture.damage, 0, 0, capture_box.width, capture_box.height);
        render_animated_range(entries, i, end, stop, &capture);
        pixman_region32_fini(&capture.damage);
        fx_render_pass_end_capture(pass, &capture_box, &data->damage);
        i = end - 1;
        continue;
      }
    }
    const bool has_animation_clip = animation->output_clip_enabled && !data->shadow_capture;
    struct wlr_box output_box = {0};
    if (has_animation_clip) {
      output_box = animation->output_clip;
      output_box.x += lx - data->logical.x;
      output_box.y += ly - data->logical.y;
      transform_output_box(&output_box, data);
    }
    pixman_region32_t ancestor_clip;
    pixman_region32_init(&ancestor_clip);
    bool has_clip = scene_node_ancestor_clip(animation->node, lx, ly, &ancestor_clip);
    pixman_region32_t own_clip;
    pixman_region32_init(&own_clip);
    if (scene_node_local_clip(animation->node, lx, ly, &own_clip)) {
      if (has_clip) {
        pixman_region32_intersect(&ancestor_clip, &ancestor_clip, &own_clip);
      } else {
        pixman_region32_copy(&ancestor_clip, &own_clip);
      }
      has_clip = true;
    }
    pixman_region32_fini(&own_clip);
    if (has_clip) {
      pixman_region32_translate(&ancestor_clip, -data->logical.x, -data->logical.y);
      logical_to_buffer_coords(&ancestor_clip, data, false);
    }
    // A persistent slot this frame's damage misses would composite nothing and blank its history.
    const bool persistent_damaged =
        animation->persistent && persistent_effect_damaged(animation, data, has_clip ? &ancestor_clip : NULL);
    bool isolated = false;
    if (animation->isolation_group != NULL
        && data->backdrop_group == NULL
        && data->workspace_group == NULL
        && !data->shadow_capture
        && pass->has_blur) {
      isolated = fx_render_pass_begin_isolation(pass);
      if (isolated) {
        struct render_data backdrop = *data;
        backdrop.backdrop_group = animation->isolation_group;
        pixman_region32_init_rect(&backdrop.damage, 0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);
        render_background(
            data->render_pass, animation->scene, pass->buffer->buffer, &backdrop.damage, WLR_RENDER_BLEND_MODE_NONE
        );
        render_animated_range(entries, data->entry_count - 1, i + 1, NULL, &backdrop);
        pixman_region32_fini(&backdrop.damage);
        pass->isolation_content = true;
      }
    }
    bool captured[FX_ANIMATION_SLOTS] = {0};
    bool captured_any = false;
    for (int slot = FX_ANIMATION_SLOTS - 1; slot >= 0; slot--) {
      struct fx_effect_shader* shader = animation->shaders[slot];
      if (shader != NULL
          && !(
              (data->backdrop_group != NULL || data->workspace_group != NULL)
              && animation->isolation_group != NULL
              && slot == (int)animation->isolation_slot
          )
          && shader->renderer == pass->buffer->renderer
          && !fx_slot_in_place(slot)
          && (persistent_damaged || !fx_slot_persistent(slot))) {
        captured[slot] = fx_render_pass_begin_animation(pass);
        captured_any |= captured[slot];
      }
    }
    // Without a capture to clip, the output clip limits the subtree and its in-place slots.
    struct render_data clipped;
    const struct render_data* subtree = data;
    if (!captured_any && has_animation_clip) {
      clipped = *data;
      pixman_region32_init(&clipped.damage);
      pixman_region32_copy(&clipped.damage, &data->damage);
      pixman_region32_intersect_rect(
          &clipped.damage, &clipped.damage, output_box.x, output_box.y, output_box.width, output_box.height
      );
      subtree = &clipped;
    }
    render_animated_range(entries, i, end, animation->node, subtree);

    pixman_region32_t bounds;
    pixman_region32_init(&bounds);
    scene_node_bounds(animation->node, lx, ly, &bounds);
    const pixman_box32_t* extents = pixman_region32_extents(&bounds);
    struct wlr_box logical_box = {
        .x = extents->x1 - data->logical.x,
        .y = extents->y1 - data->logical.y,
        .width = extents->x2 - extents->x1,
        .height = extents->y2 - extents->y1,
    };
    struct wlr_box box = logical_box;
    transform_output_box(&box, data);
    pixman_region32_t clip;
    pixman_region32_init(&clip);
    pixman_region32_copy(&clip, &subtree->damage);
    if (has_clip) {
      pixman_region32_intersect(&clip, &clip, &ancestor_clip);
    }
    render_in_place_slots(animation, data, lx, ly, &box, &logical_box, &clip);
    pixman_region32_t output_clip;
    bool has_output_clip = false;
    if (has_animation_clip) {
      pixman_region32_init(&output_clip);
      pixman_region32_copy(&output_clip, &clip);
      pixman_region32_intersect_rect(
          &output_clip, &output_clip, output_box.x, output_box.y, output_box.width, output_box.height
      );
      has_output_clip = true;
    }
    int final_slot = -1;
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
      if (captured[slot]) {
        final_slot = (int)slot;
      }
    }
    const int expand = animation_expand(animation);
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
      if (captured[slot]) {
        const pixman_region32_t* composite_clip = has_output_clip && (int)slot == final_slot ? &output_clip : &clip;
        struct fx_effect_geometry geometry;
        const bool has_geometry = slot == FX_SLOT_BORDER_EFFECT
            && fx_effect_shader_kind(animation->shaders[slot]) == FX_EFFECT_BORDER
            && scene_border_geometry(animation->node, lx, ly, extents, &geometry);
        const struct fx_effect_composite composite = {
            .shader = animation->shaders[slot],
            .parameters = &animation->parameters[slot],
            .audio = data->audio,
            .box = box,
            .logical_box = logical_box,
            .transform = data->transform,
            .expand = expand,
            .capture_clip = &clip,
            .output_clip = composite_clip,
            .history = &animation->histories[slot],
            .output = data->output->output,
            .update_history =
                !data->shadow_capture && data->backdrop_group == NULL && !workspace_repeated(animation->node, data),
            .geometry = has_geometry ? &geometry : NULL,
            .light = slot == FX_SLOT_BORDER_EFFECT
                    && animation->light != NULL
                    && animation->light->rect->node.enabled
                    && !data->shadow_capture
                    && !data->effect_capture
                    && data->backdrop_group == NULL
                ? animation->light->cache
                : NULL,
            .role = data->effect_capture ? 1 : 0,
        };
        fx_render_pass_end_effect(pass, &composite);
      }
    }
    if (isolated && !captured_any) {
      fx_render_pass_cancel_isolation(pass);
    }
    pixman_region32_fini(&bounds);
    pixman_region32_fini(&ancestor_clip);
    if (has_output_clip) {
      pixman_region32_fini(&output_clip);
    }
    pixman_region32_fini(&clip);
    if (subtree == &clipped) {
      pixman_region32_fini(&clipped.damage);
    }
    i = end - 1;
  }
}

static void scene_handle_linux_dmabuf_v1_destroy(struct wl_listener* listener, void* data) {
  struct wlr_scene* scene = wl_container_of(listener, scene, linux_dmabuf_v1_destroy);
  wl_list_remove(&scene->linux_dmabuf_v1_destroy.link);
  wl_list_init(&scene->linux_dmabuf_v1_destroy.link);
  scene->linux_dmabuf_v1 = NULL;
}

void wlr_scene_set_linux_dmabuf_v1(struct wlr_scene* scene, struct wlr_linux_dmabuf_v1* linux_dmabuf_v1) {
  assert(scene->linux_dmabuf_v1 == NULL);
  scene->linux_dmabuf_v1 = linux_dmabuf_v1;
  scene->linux_dmabuf_v1_destroy.notify = scene_handle_linux_dmabuf_v1_destroy;
  wl_signal_add(&linux_dmabuf_v1->events.destroy, &scene->linux_dmabuf_v1_destroy);
}

static void scene_handle_gamma_control_manager_v1_set_gamma(struct wl_listener* listener, void* data) {
  const struct wlr_gamma_control_manager_v1_set_gamma_event* event = data;
  struct wlr_scene* scene = wl_container_of(listener, scene, gamma_control_manager_v1_set_gamma);
  struct wlr_scene_output* output = wlr_scene_get_scene_output(scene, event->output);
  if (!output) {
    // this scene might not own this output.
    return;
  }

  output->gamma_lut_changed = true;
  output->gamma_lut = event->control;
  wlr_color_transform_unref(output->gamma_lut_color_transform);
  output->gamma_lut_color_transform = wlr_gamma_control_v1_get_color_transform(event->control);
  wlr_output_schedule_frame(output->output);
}

static void scene_handle_gamma_control_manager_v1_destroy(struct wl_listener* listener, void* data) {
  struct wlr_scene* scene = wl_container_of(listener, scene, gamma_control_manager_v1_destroy);
  wl_list_remove(&scene->gamma_control_manager_v1_destroy.link);
  wl_list_init(&scene->gamma_control_manager_v1_destroy.link);
  wl_list_remove(&scene->gamma_control_manager_v1_set_gamma.link);
  wl_list_init(&scene->gamma_control_manager_v1_set_gamma.link);
  scene->gamma_control_manager_v1 = NULL;

  struct wlr_scene_output* output;
  wl_list_for_each(output, &scene->outputs, link) {
    output->gamma_lut_changed = false;
    output->gamma_lut = NULL;
    wlr_color_transform_unref(output->gamma_lut_color_transform);
    output->gamma_lut_color_transform = NULL;
  }
}

void wlr_scene_set_gamma_control_manager_v1(
    struct wlr_scene* scene, struct wlr_gamma_control_manager_v1* gamma_control
) {
  assert(scene->gamma_control_manager_v1 == NULL);
  scene->gamma_control_manager_v1 = gamma_control;

  scene->gamma_control_manager_v1_destroy.notify = scene_handle_gamma_control_manager_v1_destroy;
  wl_signal_add(&gamma_control->events.destroy, &scene->gamma_control_manager_v1_destroy);
  scene->gamma_control_manager_v1_set_gamma.notify = scene_handle_gamma_control_manager_v1_set_gamma;
  wl_signal_add(&gamma_control->events.set_gamma, &scene->gamma_control_manager_v1_set_gamma);
}

static void scene_handle_color_manager_v1_destroy(struct wl_listener* listener, void* data) {
  struct wlr_scene* scene = wl_container_of(listener, scene, color_manager_v1_destroy);
  wl_list_remove(&scene->color_manager_v1_destroy.link);
  wl_list_init(&scene->color_manager_v1_destroy.link);
  scene->color_manager_v1 = NULL;
}

void wlr_scene_set_color_manager_v1(struct wlr_scene* scene, struct wlr_color_manager_v1* manager) {
  assert(scene->color_manager_v1 == NULL);
  scene->color_manager_v1 = manager;

  scene->color_manager_v1_destroy.notify = scene_handle_color_manager_v1_destroy;
  wl_signal_add(&manager->events.destroy, &scene->color_manager_v1_destroy);
}

static void scene_output_handle_destroy(struct wlr_addon* addon) {
  struct wlr_scene_output* scene_output = wl_container_of(addon, scene_output, addon);
  wlr_scene_output_destroy(scene_output);
}

static const struct wlr_addon_interface output_addon_impl = {
    .name = "wlr_scene_output",
    .destroy = scene_output_handle_destroy,
};

static void scene_node_output_update(
    struct wlr_scene_node* node, struct wl_list* outputs, struct wlr_scene_output* ignore,
    struct wlr_scene_output* force
) {
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) { scene_node_output_update(child, outputs, ignore, force); }
    return;
  }

  update_node_update_outputs(node, outputs, ignore, force);
}

static void scene_output_update_geometry(struct wlr_scene_output* scene_output, bool force_update) {
  scene_output_damage_whole(scene_output);

  scene_node_output_update(
      &scene_output->scene->tree.node, &scene_output->scene->outputs, NULL, force_update ? scene_output : NULL
  );
}

// Gives the frame being built all pending damage: only what comes after it is late.
static void scene_output_take_damage(struct wlr_scene_output* scene_output, struct wlr_output_state* state) {
  wlr_output_state_set_damage(state, &scene_output->pending_commit_damage);
  scene_output->frame_uncommitted = true;
  pixman_region32_clear(&scene_output->late_commit_damage);
  pixman_region32_clear(&scene_output->late_backdrop_damage);
}

// A committed buffer acknowledges its damage, or all pending damage when it carries none. Damage that came while the
// render thread held the frame is not in its picture, so it stays pending for the next one.
static void
scene_output_acknowledge_damage(struct wlr_scene_output* scene_output, const struct wlr_output_state* state) {
  if (state->committed & WLR_OUTPUT_STATE_DAMAGE) {
    const bool scanout = state->buffer != NULL && state->buffer == scene_output->scanout_damage_buffer;
    const pixman_region32_t* shown = scanout ? &scene_output->scanout_damage : &state->damage;
    pixman_region32_subtract(&scene_output->pending_commit_damage, &scene_output->pending_commit_damage, shown);
    pixman_region32_subtract(&scene_output->pending_backdrop_damage, &scene_output->pending_backdrop_damage, shown);
  } else {
    pixman_region32_clear(&scene_output->pending_commit_damage);
    pixman_region32_clear(&scene_output->pending_backdrop_damage);
  }
  pixman_region32_union(
      &scene_output->pending_commit_damage, &scene_output->pending_commit_damage, &scene_output->late_commit_damage
  );
  pixman_region32_union(
      &scene_output->pending_backdrop_damage, &scene_output->pending_backdrop_damage, &scene_output->late_backdrop_damage
  );
  scene_output->frame_uncommitted = false;
  pixman_region32_clear(&scene_output->late_commit_damage);
  pixman_region32_clear(&scene_output->late_backdrop_damage);
}

static bool overlay_entry_covers_output(const struct render_list_entry*, const struct render_data*, bool*);
static void scene_output_unlock_layer_buffers(struct wlr_scene_output*);

// Whether the buffer's texels are drawn as they are on an output that converts no colours.
static bool plain_srgb_buffer(const struct wlr_scene_buffer* b) {
  return !b->is_single_pixel_buffer
      && b->tint[3] == 0.0f
      && b->transfer_function == 0
      && !b->has_custom_primaries
      && (b->primaries == 0 || b->primaries == WLR_COLOR_NAMED_PRIMARIES_SRGB)
      && b->luminances.reference == 0.0f
      && b->luminance_multiplier == 1.0f
      && !b->absolute_luminance;
}

bool wlr_scene_buffer_joins_glass(const struct wlr_scene_buffer* window, const struct wlr_scene_output* output) {
  if (output->combined_color_transform != NULL || !plain_srgb_buffer(window)) {
    return false;
  }
  const struct wlr_client_buffer* client = window->buffer != NULL ? wlr_client_buffer_get(window->buffer) : NULL;
  struct wlr_texture* texture = window->texture != NULL ? window->texture : client != NULL ? client->texture : NULL;
  if (texture != NULL && fx_get_texture(texture)->target != GL_TEXTURE_2D) {
    return false;
  }
  // A crop can sample with a clamp, which the draw of both lacks.
  const struct wlr_fbox* src = &window->src_box;
  const double width = texture != NULL ? texture->width : window->buffer != NULL ? (double)window->buffer->width : 0;
  const double height = texture != NULL ? texture->height : window->buffer != NULL ? (double)window->buffer->height : 0;
  return wlr_fbox_empty(src) || (src->x <= 0.0 && src->y <= 0.0 && src->width >= width && src->height >= height);
}

static bool plain_output_buffer(struct render_list_entry* entry, const struct render_data* data) {
  bool opaque;
  if (!overlay_entry_covers_output(entry, data, &opaque)) {
    return false;
  }
  struct wlr_scene_buffer* b = wlr_scene_buffer_from_node(entry->node);
  const struct wlr_fbox full = {.width = data->trans_width, .height = data->trans_height};
  return (entry == data->entries ? b->buffer_is_opaque : opaque)
      && b->transform == WL_OUTPUT_TRANSFORM_NORMAL
      && (wlr_fbox_empty(&b->src_box) || wlr_fbox_equal(&b->src_box, &full))
      && wlr_box_empty(&b->corner_box)
      && wlr_box_empty(&b->fill_box)
      && fx_corner_radii_is_empty(&b->corners)
      && wlr_fbox_empty(&b->exact_box)
      && plain_srgb_buffer(b);
}

// Outside intervening layers and their sampling reach, the held frame and the live image share one draw.
static bool prepare_output_fade(struct render_data* data) {
  struct render_list_entry* top = data->entries;
  if (data->entry_count < 2
      || top->node->type != WLR_SCENE_NODE_BUFFER
      || wlr_scene_buffer_from_node(top->node)->opacity >= 1.0f
      || data->planes != NULL
      || data->transform != WL_OUTPUT_TRANSFORM_NORMAL
      || data->hdr
      || data->transient_effects
      || data->persistent_visible
      || data->effect_capture
      || !plain_output_buffer(top, data)) {
    return false;
  }
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  struct wlr_scene_buffer* held = wlr_scene_buffer_from_node(top->node);
  if (pass->color_transform != NULL || !data->output->scene->calculate_visibility
      || held->wait_timeline != NULL || held->texture == NULL
      || outer_animation(top->node, NULL, data) != NULL
      || fx_get_texture(held->texture)->target != GL_TEXTURE_2D) {
    return false;
  }
  pixman_region32_init(&data->fade_region);
  entry_render_region(top, data, &data->fade_region);
  pixman_region32_t region;
  pixman_region32_init(&region);
  for (int i = 1; i < data->entry_count && pixman_region32_not_empty(&data->fade_region); i++) {
    struct render_list_entry* entry = &top[i];
    struct wlr_scene_node* node = entry->node;
    if (outer_animation(node, NULL, data) != NULL || node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
      break;
    }
    entry_render_region(entry, data, &region);
    if (plain_output_buffer(entry, data)) {
      struct wlr_texture* live =
          scene_buffer_get_texture(wlr_scene_buffer_from_node(node), data->output->output->renderer);
      if (live != NULL && live->width == held->texture->width && live->height == held->texture->height
          && live->width == (uint32_t)data->trans_width && live->height == (uint32_t)data->trans_height) {
        pixman_region32_intersect(&data->fade_region, &data->fade_region, &region);
        if (pixman_region32_not_empty(&data->fade_region)) {
          data->fade_base = entry;
          data->fade_texture = held->texture;
        }
      }
      break;
    }
    if (node->type == WLR_SCENE_NODE_BLUR) {
      const int reach = blur_data_reach(&data->blur_data)
          + scene_blur_lens_reach(wlr_scene_blur_from_node(node), data->scale);
      wlr_region_expand(&region, &region, reach);
    }
    pixman_region32_subtract(&data->fade_region, &data->fade_region, &region);
  }
  pixman_region32_fini(&region);
  if (data->fade_base == NULL) {
    pixman_region32_fini(&data->fade_region);
    return false;
  }
  return true;
}

static void
render_workspace_scene(const struct wlr_scene_output_state_options* options, struct render_data* data) {
  if (options->workspace_from == NULL) {
    const bool fade = prepare_output_fade(data);
    render_animated_range(data->entries, data->entry_count - 1, 0, NULL, data);
    if (fade) {
      pixman_region32_fini(&data->fade_region);
      data->fade_base = NULL;
      data->fade_texture = NULL;
    }
    return;
  }
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  struct scene_animation* from = scene_animation_get(options->workspace_from);
  struct scene_animation* to = options->workspace_to != NULL ? scene_animation_get(options->workspace_to) : from;
  if (from == NULL || to == NULL || from->isolation_group == NULL || to->isolation_group == NULL) {
    pass->animation_failed = true;
    return;
  }
  const unsigned slot = from->isolation_slot;
  if (from->shaders[slot] == NULL || from->shaders[slot]->renderer != pass->buffer->renderer) {
    pass->animation_failed = true;
    return;
  }
  const struct fx_effect_composite composite = {
      .shader = from->shaders[slot],
      .parameters = &from->parameters[slot],
      .audio = data->audio,
      .box = {.width = pass->buffer->buffer->width, .height = pass->buffer->buffer->height},
      .logical_box = {.width = data->logical.width, .height = data->logical.height},
      .transform = data->transform,
      .capture_clip = &data->damage,
      .output_clip = &data->damage,
      .history = &from->histories[slot],
      .output = data->output->output,
      .update_history = true,
      .replace = true,
      .role = data->effect_capture ? 1 : 0,
  };
  for (unsigned face = 0; face < 2; face++) {
    if (!fx_render_pass_begin_animation(pass)) {
      if (face != 0) {
        // Unwind the first capture; strict submission rejects this frame.
        fx_render_pass_end_capture(pass, &composite.box, &data->damage);
      }
      return;
    }
    struct render_data source = *data;
    source.workspace_group = face == 0 ? from->isolation_group : to->isolation_group;
    source.workspace_second = face != 0;
    source.workspace_same = from->isolation_group == to->isolation_group;
    render_background(
        data->render_pass, data->output->scene, pass->buffer->buffer, &data->damage, WLR_RENDER_BLEND_MODE_NONE
    );
    render_animated_range(data->entries, data->entry_count - 1, 0, NULL, &source);
  }
  fx_render_pass_end_workspace(pass, &composite);
}

struct scene_output_effects {
  struct wlr_addon addon;
  struct wlr_scene_output* output;
  struct wl_listener destroy;
  bool in_capture;
  bool capture_was_pending;
  float audio[FX_AUDIO_VALUES];
  struct fx_effect_shader* screen;
  struct fx_animation_parameters screen_parameters;
  struct fx_animation_history screen_history;
  struct fx_effect_shader* cursor;
  struct fx_animation_parameters cursor_parameters;
  struct fx_animation_history cursor_history;
  int cursor_radius;
  uint64_t motion_time;
  unsigned motion_count;
  struct {
    double x, y;
    uint64_t time;
  } motion[64];
  double pointer_x, pointer_y; // layout coordinates
  bool pointer_visible;        // shown and inside the output
};

// Drops the effect captures this scene output saved into its swapchain buffers.
static void output_effects_release_capture(struct wlr_scene_output* scene_output) {
  struct wlr_renderer* renderer = scene_output->output->renderer;
  if (renderer == NULL || !wlr_renderer_is_fx(renderer)) {
    return;
  }
  struct fx_renderer* fx_renderer = fx_get_renderer(renderer);
  // Dropping a capture removes its framebuffer from this list: rescan after each.
  bool released;
  do {
    released = false;
    struct fx_framebuffer* buffer;
    wl_list_for_each(buffer, &fx_renderer->buffers, link) {
      if (buffer->effect_capture_owner == scene_output) {
        fx_framebuffer_release_effect_capture(buffer);
        released = true;
        break;
      }
    }
  } while (released);
}

static void scene_output_effects_destroy(struct wlr_addon* addon) {
  struct scene_output_effects* effects = wl_container_of(addon, effects, addon);
  output_effects_release_capture(effects->output);
  effects->output->output_effects_configured = false;
  fx_effect_shader_unref(effects->screen);
  fx_effect_shader_unref(effects->cursor);
  fx_animation_history_finish(&effects->screen_history);
  fx_animation_history_finish(&effects->cursor_history);
  wl_list_remove(&effects->destroy.link);
  wlr_addon_finish(addon);
  free(effects);
}

static const struct wlr_addon_interface scene_output_effects_impl = {
    .name = "scene_output_effects",
    .destroy = scene_output_effects_destroy,
};

static void scene_output_effects_handle_destroy(struct wl_listener* listener, void* data) {
  struct scene_output_effects* effects = wl_container_of(listener, effects, destroy);
  scene_output_effects_destroy(&effects->addon);
}

static struct scene_output_effects* scene_output_effects_get(struct wlr_scene_output* output, bool create) {
  struct wlr_addon* addon = wlr_addon_find(&output->output->addons, output, &scene_output_effects_impl);
  if (addon != NULL) {
    struct scene_output_effects* effects = wl_container_of(addon, effects, addon);
    return effects;
  }
  if (!create) {
    return NULL;
  }
  struct scene_output_effects* effects = calloc(1, sizeof(*effects));
  if (effects == NULL) {
    return NULL;
  }
  effects->output = output;
  fx_animation_history_init(&effects->screen_history);
  fx_animation_history_init(&effects->cursor_history);
  wlr_addon_init(&effects->addon, &output->output->addons, output, &scene_output_effects_impl);
  effects->destroy.notify = scene_output_effects_handle_destroy;
  wl_signal_add(&output->events.destroy, &effects->destroy);
  return effects;
}

static bool effect_reads_audio(struct fx_effect_shader* shader) {
  return fx_effect_shader_reads(shader, "andromeda_audio_bands") || fx_effect_shader_reads(shader, "andromeda_audio_ready");
}

bool wlr_scene_output_audio_active(struct wlr_scene_output* output) {
  if (!output->output->enabled) {
    return false;
  }
  struct scene_output_effects* out = scene_output_effects_get(output, false);
  if (out != NULL && (effect_reads_audio(out->screen) || (out->pointer_visible && effect_reads_audio(out->cursor)))) {
    return true;
  }
  struct scene_effects* effects = scene_effects_get(output->scene, false);
  if (effects == NULL) {
    return false;
  }
  struct wlr_box box = {.x = output->x, .y = output->y};
  wlr_output_effective_resolution(output->output, &box.width, &box.height);
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
      if (effect_reads_audio(animation->shaders[slot]) && wlr_scene_node_visible_in_box(animation->node, &box)) {
        return true;
      }
    }
  }
  return false;
}

void wlr_scene_output_set_effect_audio(struct wlr_scene_output* output, const float audio[FX_AUDIO_VALUES]) {
  struct scene_output_effects* effects = scene_output_effects_get(output, audio[FX_AUDIO_BANDS] != 0);
  if (effects == NULL || memcmp(effects->audio, audio, sizeof(effects->audio)) == 0) {
    return;
  }
  memcpy(effects->audio, audio, sizeof(effects->audio));
  if (wlr_scene_output_audio_active(output)) {
    scene_output_damage_whole(output);
  }
}

// Drops the capture-role feedback history of every effect on `output` only.
static void scene_reset_capture_histories(struct wlr_scene* scene, struct wlr_output* output) {
  struct scene_effects* effects = scene_effects_get(scene, false);
  if (effects == NULL) {
    return;
  }
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
      fx_animation_history_reset_role(&animation->histories[slot], output, 1);
    }
  }
}

void wlr_scene_output_set_effect_capture_policy(struct wlr_scene_output* output, bool in_capture) {
  // The default (false) needs no state, so only true creates the addon.
  struct scene_output_effects* effects = scene_output_effects_get(output, in_capture);
  if (effects == NULL || effects->in_capture == in_capture) {
    return;
  }
  effects->in_capture = in_capture;
  scene_reset_capture_histories(output->scene, output->output);
  output_effects_release_capture(output);
  scene_output_damage_whole(output);
}

// The cursor effect's square in output-local logical coordinates on an output
// `width` x `height` logical px.
static struct wlr_box output_effects_cursor_box(const struct scene_output_effects* effects, int width, int height) {
  const struct wlr_scene_output* output = effects->output;
  if (effects->cursor_radius <= 0) {
    return (struct wlr_box){.width = width, .height = height};
  }
  const int r = effects->cursor_radius;
  struct wlr_box box = {
      .x = (int)floor(effects->pointer_x - output->x) - r,
      .y = (int)floor(effects->pointer_y - output->y) - r,
      .width = 2 * r + 1,
      .height = 2 * r + 1,
  };
  for (unsigned i = 0; i < effects->motion_count; ++i) {
    const int x = (int)floor(effects->motion[i].x - output->x) - r;
    const int y = (int)floor(effects->motion[i].y - output->y) - r;
    const int right = box.x + box.width > x + 2 * r + 1 ? box.x + box.width : x + 2 * r + 1;
    const int bottom = box.y + box.height > y + 2 * r + 1 ? box.y + box.height : y + 2 * r + 1;
    box.x = x < box.x ? x : box.x;
    box.y = y < box.y ? y : box.y;
    box.width = right - box.x;
    box.height = bottom - box.y;
  }
  return box;
}

static void output_effects_damage_cursor(struct scene_output_effects* effects) {
  if (effects->cursor == NULL || !effects->pointer_visible) {
    return;
  }
  struct wlr_scene_output* output = effects->output;
  int width, height;
  wlr_output_effective_resolution(output->output, &width, &height);
  const struct wlr_box box = output_effects_cursor_box(effects, width, height);
  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, box.x, box.y, box.width, box.height);
  scale_region(&damage, output->output->scale, true);
  output_to_buffer_coords(&damage, output->output);
  scene_output_damage(output, &damage);
  pixman_region32_fini(&damage);
}

bool wlr_scene_output_cursor_motion_active(struct wlr_scene_output* output) {
  struct scene_output_effects* effects = scene_output_effects_get(output, false);
  return effects != NULL && effects->pointer_visible && effects->motion_count > 0;
}

void wlr_scene_output_set_effect_time(struct wlr_scene_output* output, uint64_t msec) {
  struct scene_output_effects* effects = scene_output_effects_get(output, false);
  if (effects == NULL || effects->motion_time == msec) {
    return;
  }
  if (effects->motion_count > 0) {
    output_effects_damage_cursor(effects);
  }
  const unsigned lifetime = fx_effect_shader_reads(effects->cursor, "andromeda_pointer_path") ? 2000u : 300u;
  unsigned expired = 0;
  while (expired < effects->motion_count
         && (msec < effects->motion[expired].time || msec - effects->motion[expired].time >= lifetime)) {
    ++expired;
  }
  effects->motion_count -= expired;
  memmove(effects->motion, effects->motion + expired, effects->motion_count * sizeof(effects->motion[0]));
  effects->motion_time = msec;
}

static void output_effects_update_configured(struct scene_output_effects* effects) {
  effects->output->output_effects_configured = effects->screen != NULL || effects->cursor != NULL;
}

static const struct fx_animation_parameters output_effects_no_parameters = {0};

void wlr_scene_output_set_screen_effect(
    struct wlr_scene_output* output, struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters
) {
  struct scene_output_effects* effects = scene_output_effects_get(output, shader != NULL);
  if (effects == NULL) {
    return;
  }
  if (parameters == NULL) {
    parameters = &output_effects_no_parameters;
  }
  if (effects->screen == shader && (shader == NULL || parameters_equal(parameters, &effects->screen_parameters))) {
    return;
  }
  if (effects->screen != shader) {
    fx_animation_history_reset(&effects->screen_history);
  }
  fx_effect_shader_unref(effects->screen);
  effects->screen = fx_effect_shader_ref(shader);
  effects->screen_parameters = *parameters;
  output_effects_update_configured(effects);
  scene_output_damage_whole(output);
}

void wlr_scene_output_set_cursor_effect(
    struct wlr_scene_output* output, struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters,
    int radius
) {
  struct scene_output_effects* effects = scene_output_effects_get(output, shader != NULL);
  if (effects == NULL) {
    return;
  }
  if (parameters == NULL) {
    parameters = &output_effects_no_parameters;
  }
  if (effects->cursor == shader
      && effects->cursor_radius == radius
      && (shader == NULL || parameters_equal(parameters, &effects->cursor_parameters))) {
    return;
  }
  output_effects_damage_cursor(effects);
  // Pointer updates are dropped without a program, so a new one waits for the next push.
  if (effects->cursor != shader) {
    fx_animation_history_reset(&effects->cursor_history);
    effects->pointer_visible = false;
    effects->motion_count = 0;
  }
  fx_effect_shader_unref(effects->cursor);
  effects->cursor = fx_effect_shader_ref(shader);
  effects->cursor_radius = radius;
  effects->cursor_parameters = *parameters;
  output_effects_update_configured(effects);
  output_effects_damage_cursor(effects);
}

// Adds the rimmed glass of `node` inside `box` (layout px) to `out`.
static void glass_light_region(struct wlr_scene_node* node, const struct wlr_box* box, pixman_region32_t* out) {
  if (!node->enabled) {
    return;
  }
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) { glass_light_region(child, box, out); }
    return;
  }
  if (node->type != WLR_SCENE_NODE_BLUR) {
    return;
  }
  const struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
  if (blur->liquid <= 0.0f && blur->rim <= 0.0f) {
    return;
  }
  pixman_region32_t hit;
  pixman_region32_init_rect(&hit, box->x, box->y, box->width, box->height);
  pixman_region32_intersect(&hit, &hit, &node->visible);
  pixman_region32_union(out, out, &hit);
  pixman_region32_fini(&hit);
}

static void glass_light_damage(struct wlr_scene_output* output, pixman_region32_t* damage) {
  if (output->glass_light.reach <= 0.0f) {
    return;
  }
  const int reach = (int)ceilf(output->glass_light.reach) + 1;
  const struct wlr_box box = {
      (int)floor(output->glass_light.x) - reach, (int)floor(output->glass_light.y) - reach, 2 * reach, 2 * reach
  };
  glass_light_region(&output->scene->tree.node, &box, damage);
}

void wlr_scene_output_set_glass_light(
    struct wlr_scene_output* output, double lx, double ly, float reach, float strength
) {
  strength = fminf(strength, 1.0f);
  if (reach <= 0.0f || !(strength > 0.0f)) {
    reach = 0.0f;
    strength = 0.0f;
    lx = output->glass_light.x;
    ly = output->glass_light.y;
  }
  if (output->glass_light.x == lx && output->glass_light.y == ly && output->glass_light.reach == reach
      && output->glass_light.strength == strength) {
    return;
  }
  pixman_region32_t damage;
  pixman_region32_init(&damage);
  glass_light_damage(output, &damage);
  output->glass_light.x = lx;
  output->glass_light.y = ly;
  output->glass_light.reach = reach;
  output->glass_light.strength = strength;
  glass_light_damage(output, &damage);
  if (pixman_region32_not_empty(&damage)) {
    pixman_region32_translate(&damage, -output->x, -output->y);
    scale_region(&damage, output->output->scale, true);
    output_to_buffer_coords(&damage, output->output);
    scene_output_damage(output, &damage);
  }
  pixman_region32_fini(&damage);
}

void wlr_scene_output_set_effect_pointer(struct wlr_scene_output* output, double lx, double ly, bool visible) {
  if (!output->output_effects_configured) {
    return;
  }
  struct scene_output_effects* effects = scene_output_effects_get(output, false);
  if (effects == NULL || effects->cursor == NULL) {
    return;
  }
  int width, height;
  wlr_output_effective_resolution(output->output, &width, &height);
  const bool inside = lx >= output->x && ly >= output->y && lx < output->x + width && ly < output->y + height;
  const bool shown = visible && inside;
  if (effects->pointer_visible == shown && effects->pointer_x == lx && effects->pointer_y == ly) {
    return;
  }
  output_effects_damage_cursor(effects);
  if (effects->pointer_visible && !shown) {
    fx_animation_history_reset(&effects->cursor_history);
  }
  if (!shown) {
    effects->motion_count = 0;
  } else if (
      (fx_effect_shader_reads(effects->cursor, "andromeda_pointer_history")
       || fx_effect_shader_reads(effects->cursor, "andromeda_pointer_path"))
      && (!effects->pointer_visible || effects->pointer_x != lx || effects->pointer_y != ly)
  ) {
    // Keep the newest event while spacing older samples by about one 30 Hz frame.
    unsigned count = effects->motion_count;
    if (count >= 2 && effects->motion_time - effects->motion[count - 2].time < 32) {
      --count;
    }
    const unsigned capacity = fx_effect_shader_reads(effects->cursor, "andromeda_pointer_path") ? 64 : 8;
    if (count == capacity) {
      memmove(effects->motion, effects->motion + 1, (capacity - 1) * sizeof(effects->motion[0]));
      --count;
    }
    effects->motion[count].x = lx;
    effects->motion[count].y = ly;
    effects->motion[count].time = effects->motion_time;
    effects->motion_count = count + 1;
  }
  effects->pointer_x = lx;
  effects->pointer_y = ly;
  effects->pointer_visible = shown;
  output_effects_damage_cursor(effects);
}

static bool output_effects_active(const struct scene_output_effects* effects) {
  return effects != NULL && (effects->screen != NULL || (effects->cursor != NULL && effects->pointer_visible));
}

// Runs one output slot in place over `logical_box` of what the target holds.
// Nothing runs when the damage misses the box, so feedback history carries over.
static void render_output_effect(
    struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters,
    struct fx_animation_history* history, const struct wlr_box* logical_box, const float* pointer,
    const struct fx_cursor_path* pointer_path, const struct render_data* data
) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  if (shader == NULL || shader->renderer != pass->buffer->renderer) {
    return;
  }
  struct wlr_box box = *logical_box;
  transform_output_box(&box, data);
  if (!region_touches_box(&data->damage, &box)) {
    return;
  }
  const struct fx_effect_composite composite = {
      .shader = shader,
      .parameters = parameters,
      .audio = data->audio,
      .box = box,
      .logical_box = *logical_box,
      .transform = data->transform,
      .capture_clip = &data->damage,
      .output_clip = &data->damage,
      .history = history,
      .output = data->output->output,
      .update_history = true,
      .role = data->effect_capture ? 1 : 0,
      .pointer = pointer,
      .pointer_path = pointer_path,
  };
  fx_render_pass_effect_in_place(pass, &composite);
}

// The screen slot, then the cursor slot over its result.
static void render_output_effects(struct scene_output_effects* effects, const struct render_data* data) {
  if (effects == NULL || (data->effect_capture && !data->capture_keeps_effects)) {
    return;
  }
  const struct wlr_box whole = {.width = data->logical.width, .height = data->logical.height};
  render_output_effect(
      effects->screen, &effects->screen_parameters, &effects->screen_history, &whole, NULL, NULL, data
  );
  if (effects->cursor == NULL || !effects->pointer_visible) {
    return;
  }
  const struct wlr_box box = output_effects_cursor_box(effects, data->logical.width, data->logical.height);
  const float pointer[2] = {
      box.width > 0 ? (float)((effects->pointer_x - effects->output->x - box.x) / box.width) : 0,
      box.height > 0 ? (float)((effects->pointer_y - effects->output->y - box.y) / box.height) : 0,
  };
  struct fx_animation_parameters parameters = effects->cursor_parameters;
  struct fx_uniform* count = fx_parameters_add_uniform(&parameters, "andromeda_pointer_count", FX_UNIFORM_INT, 1);
  struct fx_uniform* history = fx_parameters_add_uniform(&parameters, "andromeda_pointer_history", FX_UNIFORM_VEC4, 8);
  struct fx_cursor_path path = {.count = effects->motion_count};
  if (count != NULL && history != NULL) {
    count->ints[0] = effects->motion_count;
    for (unsigned i = 0; i < effects->motion_count; ++i) {
      path.points[i][0] = (effects->motion[i].x - effects->output->x - box.x) / box.width;
      path.points[i][1] = (effects->motion[i].y - effects->output->y - box.y) / box.height;
      path.points[i][2] = (effects->motion_time - effects->motion[i].time) / 1000.0f;
      path.points[i][3] = (effects->motion[i].time % 60000) / 1000.0f;
      if (i < 8) {
        memcpy(history->floats + 4 * i, path.points[i], 4 * sizeof(float));
      }
    }
  }
  render_output_effect(effects->cursor, &parameters, &effects->cursor_history, &box, pointer, &path, data);
}

void wlr_scene_output_damage_whole_for_test(struct wlr_scene_output* scene_output) {
  scene_output_damage_whole(scene_output);
}

void wlr_scene_output_acknowledge_damage_for_test(
    struct wlr_scene_output* scene_output, const struct wlr_output_state* state
) {
  scene_output_acknowledge_damage(scene_output, state);
}

static bool scene_output_hdr_white_point_active(
    const struct wlr_scene_output* scene_output, const struct wlr_output_image_description* description
) {
  return scene_output->hdr_white_point_active
      && description != NULL
      && description->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ;
}

static void scene_output_update_hdr_white_point_cursor(
    struct wlr_scene_output* scene_output, const struct wlr_output_image_description* description, bool enabled
) {
  const bool lock = enabled && scene_output_hdr_white_point_active(scene_output, description);
  if (lock == scene_output->hdr_white_point_cursor_locked) {
    return;
  }

  wlr_output_lock_software_cursors(scene_output->output, lock);
  scene_output->hdr_white_point_cursor_locked = lock;
}

// The one place the video layer block changes. A timed block never replaces a block for the output's life: that one
// ends only with ALLOWED, when the output turns off or changes mode.
// About 10 s of overlay attempts.
#define VIDEO_BLOCK_ATTEMPTS 600

// A video of this format takes no layer in the next overlay attempts.
static void
scene_output_block_video(struct wlr_scene_output* scene_output, uint16_t attempts, uint32_t format, uint64_t modifier) {
  scene_output->overlay_video_block = attempts;
  scene_output->overlay_video_rejected_format = format;
  scene_output->overlay_video_rejected_modifier = modifier;
}

static void scene_output_set_picture(struct wlr_scene_output* scene_output, struct wlr_buffer* buffer) {
  if (buffer != NULL) {
    wlr_buffer_lock(buffer);
  }
  wlr_buffer_unlock(scene_output->plane_picture);
  scene_output->plane_picture = buffer;
}

static void scene_output_handle_commit(struct wl_listener* listener, void* data) {
  struct wlr_scene_output* scene_output = wl_container_of(listener, scene_output, output_commit);
  struct wlr_output_event_commit* event = data;
  const struct wlr_output_state* state = event->state;

  scene_output_update_hdr_white_point_cursor(
      scene_output, scene_output->output->image_description, scene_output->output->enabled
  );

  // if the output has been committed with a certain damage, we know that region
  // will be acknowledged by the backend so we don't need to keep track of it
  // anymore
  if (state->committed & WLR_OUTPUT_STATE_BUFFER) {
    scene_output_acknowledge_damage(scene_output, state);
    wlr_buffer_unlock(scene_output->shown_picture);
    scene_output->shown_picture =
        state->buffer != NULL && state->buffer == scene_output->built_picture ? wlr_buffer_lock(state->buffer) : NULL;
    scene_output->shown_picture_point = scene_output->built_picture_point;
  }

  if ((state->committed & WLR_OUTPUT_STATE_ENABLED) && !state->enabled) {
    wlr_buffer_unlock(scene_output->shown_picture);
    scene_output->shown_picture = NULL;
    scene_output_set_picture(scene_output, NULL);
    // The next frame may be long in coming, and the client may show this buffer on another output until then.
    scene_output_unlock_layer_buffers(scene_output);
  }
  if (state->committed & (WLR_OUTPUT_STATE_ENABLED | WLR_OUTPUT_STATE_MODE)) {
    scene_output->overlay_video_block = 0;
  }
  if (scene_output->plane_layout != WLR_SCENE_PLANE_NONE && (state->committed & WLR_OUTPUT_STATE_LAYERS)) {
    scene_output->plane_refusals = 0;
  }

  bool force_update =
      state->committed & (WLR_OUTPUT_STATE_TRANSFORM | WLR_OUTPUT_STATE_SCALE | WLR_OUTPUT_STATE_SUBPIXEL);

  if (force_update || state->committed & (WLR_OUTPUT_STATE_MODE | WLR_OUTPUT_STATE_ENABLED)) {
    scene_output_update_geometry(scene_output, force_update);
    fx_offscreen_buffers_drop_outlines(scene_output->output);
  }
  // The cache's blur size follows the scale of the output it is on (blur_data_at_scale).
  if (state->committed & WLR_OUTPUT_STATE_SCALE) {
    scene_output_dirty_optimized_blur(scene_output, &scene_output->scene->tree.node);
  }

  if (scene_output->scene->debug_damage_option == WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT
      && !wl_list_empty(&scene_output->damage_highlight_regions)) {
    wlr_output_schedule_frame(scene_output->output);
  }

  TRACY_WHEN_CONNECTED({
    // Queue a new frame as soon as possible when profiling
    wlr_output_schedule_frame(scene_output->output);
  })

  // Next time the output is enabled, try to re-apply the gamma LUT
  if (scene_output->scene->gamma_control_manager_v1
      && (state->committed & WLR_OUTPUT_STATE_ENABLED)
      && !scene_output->output->enabled) {
    scene_output->gamma_lut_changed = true;
  }
}
// Convert output damage to scene coordinates once.
static void scene_output_damage_output_space(struct wlr_scene_output* scene_output, const pixman_region32_t* damage) {
  struct wlr_output* output = scene_output->output;

  int width, height;
  wlr_output_transformed_resolution(output, &width, &height);

  pixman_region32_t transformed;
  pixman_region32_init(&transformed);
  pixman_region32_copy(&transformed, damage);
  wlr_region_transform(&transformed, &transformed, wlr_output_transform_invert(output->transform), width, height);
  scene_output_damage(scene_output, &transformed);
  pixman_region32_fini(&transformed);
}

static void scene_output_handle_damage(struct wl_listener* listener, void* data) {
  struct wlr_scene_output* scene_output = wl_container_of(listener, scene_output, output_damage);
  struct wlr_output_event_damage* event = data;

  scene_output_damage_output_space(scene_output, event->damage);
}

void wlr_scene_output_damage_box(struct wlr_scene_output* scene_output, const struct wlr_box* box) {
  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, box->x, box->y, box->width, box->height);
  scene_output_damage_output_space(scene_output, &damage);
  pixman_region32_fini(&damage);
}

static void scene_output_handle_needs_frame(struct wl_listener* listener, void* data) {
  struct wlr_scene_output* scene_output = wl_container_of(listener, scene_output, output_needs_frame);
  wlr_output_schedule_frame(scene_output->output);
}

// The scene output itself goes with the output's addons, after every destroy listener has run. Until then a listener
// that moves nodes (such as a compositor rehoming a hidden workspace's windows) must not enter surfaces on the dying
// output: wlr_surface_send_enter would register wlr_output listeners that the running emission never reaches, and
// wlr_output_finish aborts on them. Leaving the scene's output list first keeps every later update away from it.
static void scene_output_handle_output_destroy(struct wl_listener* listener, void* data) {
  struct wlr_scene_output* scene_output = wl_container_of(listener, scene_output, output_destroy);
  struct wlr_scene* scene = scene_output->scene;
  scene_node_output_update(&scene->tree.node, &scene->outputs, scene_output, NULL);
  wl_list_remove(&scene_output->link);
  wl_list_init(&scene_output->link);
}

struct wlr_scene_output* wlr_scene_output_create(struct wlr_scene* scene, struct wlr_output* output) {
  struct wlr_scene_output* scene_output = calloc(1, sizeof(*scene_output));
  if (scene_output == NULL) {
    return NULL;
  }

  scene_output->output = output;
  scene_output->scene = scene;
  scene_output->direct_scanout_enabled = true;
  scene_output->overlay_planes_enabled = true;
  scene_output->direct_scanout_status = WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE;
  scene_output->hdr_white_point[0] = scene_output->hdr_white_point[1] = scene_output->hdr_white_point[2] = 1.0f;
  wlr_addon_init(&scene_output->addon, &output->addons, scene, &output_addon_impl);

  wlr_damage_ring_init(&scene_output->damage_ring);
  wlr_damage_ring_init(&scene_output->backdrop_damage_ring);
  pixman_region32_init(&scene_output->plane_clip);
  pixman_region32_init(&scene_output->plane_draw);
  pixman_region32_init(&scene_output->plane_content);
  pixman_region32_init(&scene_output->pending_commit_damage);
  pixman_region32_init(&scene_output->scanout_damage);
  pixman_region32_init(&scene_output->pending_backdrop_damage);
  pixman_region32_init(&scene_output->late_commit_damage);
  pixman_region32_init(&scene_output->late_backdrop_damage);
  pixman_region32_init(&scene_output->corners.region);
  pixman_region32_init(&scene_output->corners.changed);
  scene_output->corners.renderer_destroy.notify = scene_output_handle_corners_renderer_destroy;
  wl_list_init(&scene_output->damage_highlight_regions);

  int prev_output_index = -1;
  struct wl_list* prev_output_link = &scene->outputs;

  struct wlr_scene_output* current_output;
  wl_list_for_each(current_output, &scene->outputs, link) {
    if (prev_output_index + 1 != current_output->index) {
      break;
    }

    prev_output_index = current_output->index;
    prev_output_link = &current_output->link;
  }

  int drm_fd = wlr_backend_get_drm_fd(output->backend);
  if (drm_fd >= 0
      && output->backend->features.timeline
      && output->renderer != NULL
      && output->renderer->features.timeline) {
    scene_output->in_timeline = wlr_drm_syncobj_timeline_create(drm_fd);
    scene_output->out_timeline = wlr_drm_syncobj_timeline_create(drm_fd);
    if (scene_output->in_timeline == NULL || scene_output->out_timeline == NULL) {
      wlr_drm_syncobj_timeline_unref(scene_output->in_timeline);
      wlr_drm_syncobj_timeline_unref(scene_output->out_timeline);
      return NULL;
    }
  }

  scene_output->index = prev_output_index + 1;
  assert(scene_output->index < 64);
  wl_list_insert(prev_output_link, &scene_output->link);

  wl_signal_init(&scene_output->events.destroy);

  scene_output->output_commit.notify = scene_output_handle_commit;
  wl_signal_add(&output->events.commit, &scene_output->output_commit);

  scene_output->output_damage.notify = scene_output_handle_damage;
  wl_signal_add(&output->events.damage, &scene_output->output_damage);

  scene_output->output_needs_frame.notify = scene_output_handle_needs_frame;
  wl_signal_add(&output->events.needs_frame, &scene_output->output_needs_frame);

  scene_output->output_destroy.notify = scene_output_handle_output_destroy;
  wl_signal_add(&output->events.destroy, &scene_output->output_destroy);

  scene_output_update_geometry(scene_output, false);

  return scene_output;
}

static void highlight_region_destroy(struct highlight_region* damage) {
  wl_list_remove(&damage->link);
  pixman_region32_fini(&damage->region);
  free(damage);
}

void wlr_scene_output_destroy(struct wlr_scene_output* scene_output) {
  if (scene_output == NULL) {
    return;
  }

  if (scene_output->hdr_white_point_cursor_locked) {
    wlr_output_lock_software_cursors(scene_output->output, false);
    scene_output->hdr_white_point_cursor_locked = false;
  }
  fx_offscreen_buffers_clear_damage_cb(scene_output->output, scene_output);

  wl_signal_emit_mutable(&scene_output->events.destroy, NULL);

  scene_node_output_update(&scene_output->scene->tree.node, &scene_output->scene->outputs, scene_output, NULL);

  assert(wl_list_empty(&scene_output->events.destroy.listener_list));

  if (scene_output->scene->blur_choice.output == scene_output) {
    scene_output->scene->blur_choice.output = NULL;
  }

  struct highlight_region *damage, *tmp_damage;
  wl_list_for_each_safe(damage, tmp_damage, &scene_output->damage_highlight_regions, link) {
    highlight_region_destroy(damage);
  }

  scene_output_unlock_layer_buffers(scene_output);
  wlr_buffer_unlock(scene_output->plane_picture);
  wlr_buffer_unlock(scene_output->shown_picture);
  wlr_output_layer_destroy(scene_output->overlay_video_layer);
  wlr_output_layer_destroy(scene_output->overlay_layer);
  wlr_addon_finish(&scene_output->addon);
  wlr_damage_ring_finish(&scene_output->damage_ring);
  wlr_damage_ring_finish(&scene_output->backdrop_damage_ring);
  pixman_region32_fini(&scene_output->plane_clip);
  pixman_region32_fini(&scene_output->plane_draw);
  pixman_region32_fini(&scene_output->plane_content);
  pixman_region32_fini(&scene_output->pending_commit_damage);
  pixman_region32_fini(&scene_output->scanout_damage);
  pixman_region32_fini(&scene_output->pending_backdrop_damage);
  pixman_region32_fini(&scene_output->late_commit_damage);
  pixman_region32_fini(&scene_output->late_backdrop_damage);
  scene_output_drop_corner_tiles(scene_output);
  pixman_region32_fini(&scene_output->corners.region);
  pixman_region32_fini(&scene_output->corners.changed);
  wl_list_remove(&scene_output->link);
  wl_list_remove(&scene_output->output_commit.link);
  wl_list_remove(&scene_output->output_damage.link);
  wl_list_remove(&scene_output->output_needs_frame.link);
  wl_list_remove(&scene_output->output_destroy.link);
  if (scene_output->in_timeline != NULL) {
    wlr_drm_syncobj_timeline_signal(scene_output->in_timeline, UINT64_MAX);
    wlr_drm_syncobj_timeline_unref(scene_output->in_timeline);
  }
  if (scene_output->out_timeline != NULL) {
    wlr_drm_syncobj_timeline_signal(scene_output->out_timeline, UINT64_MAX);
    wlr_drm_syncobj_timeline_unref(scene_output->out_timeline);
  }
  wlr_color_transform_unref(scene_output->gamma_lut_color_transform);
  wlr_color_transform_unref(scene_output->prev_gamma_lut_color_transform);
  wlr_color_transform_unref(scene_output->prev_supplied_color_transform);
  wlr_color_transform_unref(scene_output->combined_color_transform);
  wl_array_release(&scene_output->render_list);
  free(scene_output);
}

struct wlr_scene_output* wlr_scene_get_scene_output(struct wlr_scene* scene, struct wlr_output* output) {
  struct wlr_addon* addon = wlr_addon_find(&output->addons, scene, &output_addon_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct wlr_scene_output* scene_output = wl_container_of(addon, scene_output, addon);
  return scene_output;
}

void wlr_scene_output_set_position(struct wlr_scene_output* scene_output, int lx, int ly) {
  if (scene_output->x == lx && scene_output->y == ly) {
    return;
  }

  scene_output->x = lx;
  scene_output->y = ly;

  scene_output_update_geometry(scene_output, false);
}

void wlr_scene_output_set_direct_scanout_enabled(struct wlr_scene_output* scene_output, bool enabled) {
  if (scene_output->direct_scanout_enabled == enabled) {
    return;
  }

  scene_output->direct_scanout_enabled = enabled;
  scene_output_damage_whole(scene_output);
}

void wlr_scene_output_set_overlay_planes_enabled(struct wlr_scene_output* scene_output, bool enabled) {
  if (scene_output->overlay_planes_enabled == enabled) {
    return;
  }

  scene_output->overlay_planes_enabled = enabled;
  scene_output_damage_whole(scene_output);
}

void wlr_scene_output_set_planes_for_test(struct wlr_scene_output* scene_output, bool allowed) {
  scene_output->planes_for_test = allowed;
}

bool wlr_scene_output_planes_active(const struct wlr_scene_output* scene_output) {
  return scene_output->plane_layout != WLR_SCENE_PLANE_NONE;
}

void wlr_scene_output_discard_frame(struct wlr_scene_output* scene_output, bool failed) {
  wlr_damage_ring_add_whole(&scene_output->damage_ring);
  wlr_damage_ring_add_whole(&scene_output->backdrop_damage_ring);
  // The frame may have saved them without drawing them right.
  scene_output_drop_corner_tiles(scene_output);
  scene_output_set_picture(scene_output, NULL);
  if (failed && scene_output->plane_layout != WLR_SCENE_PLANE_NONE) {
    // The display refused a frame that had passed its test: composite for a while, longer each time in a row.
    const struct wlr_scene_plane_test* tested = &scene_output->plane_tested;
    if (tested->video != NULL) {
      scene_output_block_video(
          scene_output, VIDEO_BLOCK_ATTEMPTS << scene_output->plane_refusals, tested->video_format,
          tested->video_modifier
      );
    }
    scene_output->overlay_backoff = 60 << scene_output->plane_refusals;
    scene_output->plane_refusals = scene_output->plane_refusals < 6 ? scene_output->plane_refusals + 1 : 6;
  }
  scene_output->plane_tested.window = NULL;
}

// How long the picture keeps drawing the window where someone asked to read it.
#define PLANE_READ_MS 100

struct wlr_buffer* wlr_scene_output_picture(const struct wlr_scene_output* scene_output) {
  return scene_output->plane_layout != WLR_SCENE_PLANE_NONE ? scene_output->plane_picture : NULL;
}

bool wlr_scene_output_picture_holds(struct wlr_scene_output* scene_output, const struct wlr_box* box) {
  if (scene_output->plane_layout == WLR_SCENE_PLANE_NONE) {
    return true;
  }
  const struct wlr_box* window = &scene_output->plane_box;
  pixman_region32_t missing;
  pixman_region32_init_rect(&missing, window->x, window->y, window->width, window->height);
  pixman_region32_subtract(&missing, &missing, &scene_output->plane_draw);
  pixman_region32_intersect_rect(&missing, &missing, box->x, box->y, box->width, box->height);
  const bool holds = pixman_region32_empty(&missing);
  pixman_region32_fini(&missing);
  if (!holds) {
    scene_output->plane_read = *box;
    scene_output->plane_read_until_ms = get_current_time_msec() + PLANE_READ_MS;
    wlr_output_schedule_frame(scene_output->output);
  }
  return holds;
}

void wlr_scene_output_settle_planes(struct wlr_scene_output* scene_output) {
  if (scene_output->plane_layout == WLR_SCENE_PLANE_NONE) {
    return;
  }
  // The window has been still for as long as it holds its plane, so the next frame composites.
  const struct wlr_box* box = &scene_output->plane_box;
  pixman_region32_union_rect(
      &scene_output->pending_commit_damage, &scene_output->pending_commit_damage, box->x, box->y, box->width,
      box->height
  );
  if (scene_output->frame_uncommitted) {
    pixman_region32_union_rect(
        &scene_output->late_commit_damage, &scene_output->late_commit_damage, box->x, box->y, box->width, box->height
    );
  }
  wlr_output_schedule_frame(scene_output->output);
}

enum wlr_scene_direct_scanout_status
wlr_scene_output_direct_scanout_status(const struct wlr_scene_output* scene_output) {
  return scene_output->direct_scanout_status;
}

enum wlr_scene_capture_exclusion
wlr_scene_output_capture_exclusion(const struct wlr_scene_output* scene_output) {
  return scene_output->capture_exclusion;
}

const char* wlr_scene_output_overlay_refusal(const struct wlr_scene_output* scene_output) {
  return scene_output->direct_scanout_status == WLR_SCENE_DIRECT_SCANOUT_COMPOSITED
      ? scene_output->overlay_refusal
      : NULL;
}

struct wlr_scene_buffer* wlr_scene_output_direct_scanout_buffer(const struct wlr_scene_output* scene_output) {
  return scene_output->direct_scanout_buffer;
}

static void scene_output_dirty_optimized_blur(struct wlr_scene_output* output, struct wlr_scene_node* node) {
  if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
    struct wlr_scene_optimized_blur* blur = wlr_scene_optimized_blur_from_node(node);
    struct wlr_box bounds = {.width = blur->width, .height = blur->height};
    struct wlr_box output_box = {.x = output->x, .y = output->y};
    wlr_output_effective_resolution(output->output, &output_box.width, &output_box.height);
    struct wlr_box overlap;
    if (wlr_scene_node_coords(node, &bounds.x, &bounds.y) && wlr_box_intersection(&overlap, &bounds, &output_box)) {
      wlr_scene_optimized_blur_mark_dirty(blur);
    }
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    struct wlr_scene_tree* tree = wlr_scene_tree_from_node(node);
    wl_list_for_each(child, &tree->children, link) { scene_output_dirty_optimized_blur(output, child); }
  }
}

void wlr_scene_output_damage_all(struct wlr_scene_output* scene_output) { scene_output_damage_whole(scene_output); }

void wlr_scene_output_set_sdr_white_level(struct wlr_scene_output* scene_output, float nits) {
  assert(isfinite(nits) && nits >= 0.0f);
  if (scene_output->sdr_white_level == nits) {
    return;
  }

  scene_output->sdr_white_level = nits;
  scene_output->color_transform_dirty = true;
  scene_output_damage_whole(scene_output);
  // Caches on this output hold SDR content at the old white level.
  scene_output_dirty_optimized_blur(scene_output, &scene_output->scene->tree.node);
}

bool wlr_scene_output_set_sdr_transfer_function(
    struct wlr_scene_output* scene_output, enum wlr_color_transfer_function transfer_function
) {
  if (fx_output_get_sdr_transfer_function(scene_output->output) == transfer_function) {
    return true;
  }
  if (!fx_output_set_sdr_transfer_function(scene_output->output, transfer_function)) {
    return false;
  }
  fx_offscreen_buffers_invalidate_blend(scene_output->output);
  fx_renderer_clear_output_effect_buffers(scene_output->output);
  scene_output_dirty_optimized_blur(scene_output, &scene_output->scene->tree.node);
  scene_output_damage_whole(scene_output);
  return true;
}

enum wlr_color_transfer_function
wlr_scene_output_get_sdr_transfer_function(const struct wlr_scene_output* scene_output) {
  return fx_output_get_sdr_transfer_function(scene_output->output);
}

void wlr_scene_output_set_hdr_white_point(struct wlr_scene_output* scene_output, const float srgb_white[static 3]) {
  bool active = false;
  bool changed = false;
  for (size_t i = 0; i < 3; ++i) {
    assert(isfinite(srgb_white[i]) && srgb_white[i] >= 0.0f && srgb_white[i] <= 1.0f);
    active |= srgb_white[i] != 1.0f;
    changed |= scene_output->hdr_white_point[i] != srgb_white[i];
  }
  if (!changed) {
    scene_output_update_hdr_white_point_cursor(
        scene_output, scene_output->output->image_description, scene_output->output->enabled
    );
    return;
  }

  memcpy(scene_output->hdr_white_point, srgb_white, sizeof(scene_output->hdr_white_point));
  scene_output->hdr_white_point_active = active;
  scene_output->color_transform_dirty = true;
  scene_output_update_hdr_white_point_cursor(
      scene_output, scene_output->output->image_description, scene_output->output->enabled
  );
  scene_output_damage_whole(scene_output);
}

static bool scene_node_invisible(struct wlr_scene_node* node) {
  if (node->type == WLR_SCENE_NODE_TREE) {
    return true;
  } else if (node->type == WLR_SCENE_NODE_RECT) {
    struct wlr_scene_rect* rect = wlr_scene_rect_from_node(node);
    // TODO: Check if clipped region covers whole rect?
    return rect->color[3] == 0.f;
  } else if (node->type == WLR_SCENE_NODE_BORDER) {
    struct wlr_scene_border* border = wlr_scene_border_from_node(node);
    return (border->inner_width <= 0 || border->inner_color[3] == 0.f)
        && (border->outer_width <= 0 || border->outer_color[3] == 0.f);
  } else if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);

    return buffer->buffer == NULL && buffer->texture == NULL;
  } else if (node->type == WLR_SCENE_NODE_SHADOW) {
    struct wlr_scene_shadow* shadow = wlr_scene_shadow_from_node(node);

    return shadow->color[3] == 0.f;
  } else if (node->type == WLR_SCENE_NODE_BLUR) {
    return blur_node_faded_out(wlr_scene_blur_from_node(node));
  }

  return false;
}

struct render_list_constructor_data {
  struct wlr_box box;
  struct wl_array* render_list;
  bool cull_background;
  bool highlight_transparent_region;
  bool fractional_scale;
  const float* background_color;
  bool persistent_effects;
  // The scene's largest expand margin; 0 when no slot draws past its node.
  int effect_expand;
  // Set once the walk (top first) has passed the optimized blur node; it redraws what lies under it, hidden or not.
  bool below_cache;
};

static bool scene_buffer_matches_background(struct wlr_scene_buffer* scene_buffer, const float background[static 4]) {
  if (!scene_buffer->is_single_pixel_buffer
      || scene_buffer->transfer_function != 0
      || scene_buffer->has_custom_primaries
      || scene_buffer->luminances.reference > 0.0f
      || scene_buffer->luminance_multiplier != 1.0f
      || scene_buffer->absolute_luminance
      || scene_buffer->opacity != 1.0
      || !fx_corner_radii_is_empty(&scene_buffer->corners)) {
    return false;
  }
  for (size_t i = 0; i < 4; i++) {
    float component = (float)scene_buffer->single_pixel_buffer_color[i] / (float)UINT32_MAX;
    if (component != background[i]) {
      return false;
    }
  }
  return true;
}

static bool scene_rect_matches_background(struct wlr_scene_rect* scene_rect, const float background[static 4]) {
  return background[3] == 1.f
      && memcmp(scene_rect->color, background, sizeof(scene_rect->color)) == 0
      && fx_corner_radii_is_empty(&scene_rect->corners)
      && fx_corner_radii_is_empty(&scene_rect->clipped_region.corners)
      && wlr_box_empty(&scene_rect->clipped_region.area);
}

static bool construct_render_list_iterator(
    struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* acc_clip, void* _data
) {
  struct render_list_constructor_data* data = _data;

  if (scene_node_invisible(node)) {
    return false;
  }

  // The clear paints the scene's background color, so a rect that matches it
  // exactly renders nothing the clear would not. Skip it, and everything it
  // covers, except under fractional scale where the damage region is expanded
  // and the rect has to be drawn to cover the seam.
  if (node->type == WLR_SCENE_NODE_RECT
      && data->cull_background
      && (!data->fractional_scale || data->render_list->size == 0)
      && !(data->persistent_effects && effect_over_node(node) != NULL)) {
    struct wlr_scene_rect* rect = wlr_scene_rect_from_node(node);

    if (scene_rect_matches_background(rect, data->background_color)) {
      return false;
    }
  }

  // Same for a single-pixel buffer of that color
  if (node->type == WLR_SCENE_NODE_BUFFER
      && data->cull_background
      && (!data->fractional_scale || data->render_list->size == 0)
      && !(data->persistent_effects && effect_over_node(node) != NULL)) {
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);

    if (scene_buffer_matches_background(scene_buffer, data->background_color)) {
      return false;
    }
  }

  // A fully transparent single-pixel buffer (an input-only surface such as a panel click shield) draws nothing.
  if (node->type == WLR_SCENE_NODE_BUFFER && !(data->persistent_effects && effect_over_node(node) != NULL)) {
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);
    if (scene_buffer->is_single_pixel_buffer && scene_buffer->single_pixel_buffer_color[3] == 0) {
      return false;
    }
  }

  pixman_region32_t intersection;
  pixman_region32_init(&intersection);
  const int expand = data->effect_expand > 0 ? scene_node_effect_expand(node) : 0;
  if (expand > 0) {
    pixman_region32_t visible;
    pixman_region32_init(&visible);
    wlr_region_expand(&visible, &node->visible, expand);
    pixman_region32_intersect_rect(
        &intersection, &visible, data->box.x, data->box.y, data->box.width, data->box.height
    );
    pixman_region32_fini(&visible);
  } else {
    pixman_region32_intersect_rect(
        &intersection, &node->visible, data->box.x, data->box.y, data->box.width, data->box.height
    );
  }
  if (pixman_region32_empty(&intersection) && !data->below_cache) {
    pixman_region32_fini(&intersection);
    return false;
  }

  pixman_region32_fini(&intersection);
  data->below_cache = data->below_cache || node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR;

  struct render_list_entry* entry = wl_array_add(data->render_list, sizeof(*entry));
  if (!entry) {
    return false;
  }

  *entry = (struct render_list_entry){
      .node = node,
      .x = lx,
      .y = ly,
      .highlight_transparent_region = data->highlight_transparent_region,
  };

  return false;
}

static void scene_buffer_send_dmabuf_feedback(
    const struct wlr_scene* scene, struct wlr_scene_buffer* scene_buffer,
    const struct wlr_linux_dmabuf_feedback_v1_init_options* options
) {
  if (!scene->linux_dmabuf_v1) {
    return;
  }

  struct wlr_scene_surface* surface = wlr_scene_surface_try_from_buffer(scene_buffer);
  if (!surface) {
    return;
  }

  // compare to the previous options so that we don't send
  // duplicate feedback events.
  if (memcmp(options, &scene_buffer->prev_feedback_options, sizeof(*options)) == 0) {
    return;
  }

  scene_buffer->prev_feedback_options = *options;

  struct wlr_linux_dmabuf_feedback_v1 feedback = {0};
  if (!wlr_linux_dmabuf_feedback_v1_init_with_options(&feedback, options)) {
    return;
  }

  enum wl_output_transform preferred_buffer_transform = WL_OUTPUT_TRANSFORM_NORMAL;
  if (options->scanout_primary_output != NULL) {
    preferred_buffer_transform = options->scanout_primary_output->transform;
  }

  // TODO: also send wl_surface.preferred_buffer_transform when running with
  // pure software rendering
  wlr_surface_set_preferred_buffer_transform(surface->surface, preferred_buffer_transform);
  wlr_linux_dmabuf_v1_set_surface_feedback(scene->linux_dmabuf_v1, surface->surface, &feedback);

  wlr_linux_dmabuf_feedback_v1_finish(&feedback);
}

static bool color_management_is_scanout_allowed(
    const struct wlr_output_image_description* img_desc, const struct wlr_scene_buffer* buffer
) {
  if (buffer->luminance_multiplier != 1.0f
      || buffer->has_custom_primaries
      || buffer->luminances.reference > 0.0f
      || buffer->absolute_luminance) {
    return false;
  }

  // Disallow scanout if the output has colorimetry information but buffer
  // doesn't; allow it only if the output also lacks it.
  if (buffer->transfer_function == 0 && buffer->primaries == 0) {
    return img_desc == NULL;
  }

  // Untagged surfaces retain named sRGB primaries. Keep their SDR scanout
  // eligibility without treating them as explicitly tagged in the renderer.
  enum wlr_color_transfer_function transfer_function = buffer->transfer_function;
  if (transfer_function == 0) {
    transfer_function = WLR_COLOR_TRANSFER_FUNCTION_SRGB;
  }

  // If the output has colorimetry information, the buffer must match it for
  // direct scanout to be allowed.
  if (img_desc != NULL) {
    return img_desc->transfer_function == transfer_function && img_desc->primaries == buffer->primaries;
  }
  // If the output doesn't have an image description, only the implicit
  // sRGB color space can be scanned out without conversion.
  return transfer_function == WLR_COLOR_TRANSFER_FUNCTION_SRGB && buffer->primaries == WLR_COLOR_NAMED_PRIMARIES_SRGB;
}

// Whether a display plane turns the buffer into the RGB a composite draws. The DRM backend sets every plane with a video
// to BT.709 and limited range, which a composite also takes for what the client left open.
static bool plane_converts_yuv_alike(const struct wlr_scene_buffer* buffer) {
  const enum wlr_color_encoding encoding = buffer->color_encoding;
  const enum wlr_color_range range = buffer->color_range;
  return (encoding == WLR_COLOR_ENCODING_IDENTITY && range == WLR_COLOR_RANGE_FULL)
      || ((encoding == WLR_COLOR_ENCODING_NONE || encoding == WLR_COLOR_ENCODING_BT709)
          && (range == WLR_COLOR_RANGE_NONE || range == WLR_COLOR_RANGE_LIMITED));
}

enum scene_direct_scanout_result {
  // This scene node is not a candidate for scanout
  SCANOUT_INELIGIBLE,

  // This scene node is a candidate for scanout, but is currently
  // incompatible due to e.g. buffer mismatch, and if possible we'd like to
  // resolve this incompatibility.
  SCANOUT_CANDIDATE,

  // Scanout is successful.
  SCANOUT_SUCCESS,
};

// Whether an entry at the bottom of the list changes no pixel on a plane. A black rect (the fullscreen backdrop behind a
// buffer with alpha): KMS blends the primary plane over a black CRTC background, as the composite blends over a black
// clear. A blur cache, and a covered node, which is listed only as the source of one: that cache can wait for a frame
// that draws, and a frame on planes would leave it due for good.
static bool scanout_ignores(const struct wlr_scene_node* node) {
  if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR || pixman_region32_empty(&node->visible)) {
    return true;
  }
  if (node->type != WLR_SCENE_NODE_RECT) {
    return false;
  }
  const struct wlr_scene_rect* rect = wl_container_of(node, rect, node);
  return rect->color[0] == 0.0f && rect->color[1] == 0.0f && rect->color[2] == 0.0f;
}

static int scanout_list_len(const struct render_list_entry* list, int len) {
  while (len > 1 && scanout_ignores(list[len - 1].node)) {
    len--;
  }
  return len;
}

// ANDROMEDA_SCANOUT_DEBUG=1: once per second, log the nodes that keep an output composited.
static void log_composited_entries(
    struct wlr_scene* scene, const struct render_list_entry* list, int len, const char* overlay_refusal
) {
  static bool enabled = false;
  static bool checked = false;
  static int64_t last_ns = 0;
  if (!checked) {
    enabled = getenv("ANDROMEDA_SCANOUT_DEBUG") != NULL;
    checked = true;
  }
  if (!enabled) {
    return;
  }
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  const int64_t now_ns = timespec_to_nsec(&now);
  if (now_ns - last_ns < 1000000000) {
    return;
  }
  last_ns = now_ns;
  const struct scene_effects* effects = scene_effects_get(scene, false);
  wlr_log(WLR_INFO, "scanout blocked: effects transient %u persistent %u bounded %u; overlay: %s",
          effects ? effects->transient : 0, effects ? effects->persistent : 0, effects ? effects->bounded : 0,
          overlay_refusal);
  for (int i = 0; i < len; i++) {
    struct wlr_scene_node* node = list[i].node;
    int w = 0, h = 0;
    const char* kind = "tree";
    const char* app = "";
    if (node->type == WLR_SCENE_NODE_BUFFER) {
      struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
      kind = "buffer";
      scene_node_get_size(node, &w, &h);
      struct wlr_scene_surface* surface = wlr_scene_surface_try_from_buffer(buffer);
      if (surface != NULL && surface->surface->resource != NULL) {
        app = surface->surface->role != NULL ? surface->surface->role->name : "no-role";
        struct wlr_layer_surface_v1* layer = wlr_layer_surface_v1_try_from_wlr_surface(surface->surface);
        if (layer != NULL && layer->namespace != NULL) {
          app = layer->namespace;
        }
      }
    } else if (node->type == WLR_SCENE_NODE_RECT) {
      kind = "rect";
      scene_node_get_size(node, &w, &h);
    } else if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
      struct wlr_scene_optimized_blur* blur = wlr_scene_optimized_blur_from_node(node);
      pixman_region32_t work;
      pixman_region32_init(&work);
      optimized_blur_work(blur, &work);
      wlr_log(WLR_INFO, "scanout blocked: optimized blur dirty %d pending %u consumers %u work %u", blur->dirty,
              region_area(&blur->pending),
              region_area(optimized_blur_consumers(blur)),
              region_area(&work));
      pixman_region32_fini(&work);
      kind = "optimized-blur";
    }
    pixman_region32_t opaque;
    pixman_region32_init(&opaque);
    scene_node_opaque_region(scene_effects_get(scene, false), node, list[i].x, list[i].y, &opaque);
    uint32_t client_opaque = 0;
    float opacity = 1.0f;
    bool corners = false;
    if (node->type == WLR_SCENE_NODE_BUFFER) {
      struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
      client_opaque = buffer->buffer_is_opaque ? UINT32_MAX : region_area(&buffer->opaque_region);
      opacity = buffer->opacity;
      corners = !fx_corner_radii_is_empty(&buffer->corners) || !wlr_box_empty(&buffer->corner_box);
    }
    wlr_log(WLR_INFO,
            "scanout blocked: entry %d/%d %s %s at %d,%d %dx%d visible %u opaque %u (client %u alpha %.2f corners %d)",
            i + 1, len, kind, app, list[i].x, list[i].y, w, h, region_area(&node->visible), region_area(&opaque),
            client_opaque, opacity, corners);
    pixman_region32_fini(&opaque);
  }
}

// wlr_output_is_direct_scanout_allowed, minus the render locks that only keep animations composited.
static bool overlay_scanout_allowed(struct wlr_output* output, int animation_render_locks) {
  if (output->attach_render_locks > animation_render_locks) {
    return false;
  }
  struct wlr_output_cursor* cursor;
  wl_list_for_each(cursor, &output->cursors, link) {
    if (cursor->enabled && cursor->visible && cursor != output->hardware_cursor) {
      return false;
    }
  }
  return true;
}

// The buffer a plane shows for a scene buffer: the client's dmabuf, or the linear staging copy a large shm buffer is
// drawn from (fx_texture.c). NULL when only the renderer still has the picture: the client got its dmabuf back and
// draws the next one in it (fx_renderer_trim_client_imports).
static struct wlr_buffer* scene_buffer_scanout_buffer(const struct wlr_scene_buffer* scene_buffer) {
  struct wlr_buffer* buffer = scene_buffer->buffer;
  struct wlr_client_buffer* client_buffer = wlr_client_buffer_get(buffer);
  if (client_buffer == NULL) {
    return buffer;
  }
  struct wlr_buffer* shown =
      client_buffer->texture != NULL ? fx_texture_get_scanout_buffer(client_buffer->texture) : NULL;
  struct wlr_dmabuf_attributes dmabuf;
  return shown != NULL || wlr_buffer_get_dmabuf(buffer, &dmabuf) ? shown : buffer;
}

bool wlr_scene_buffer_get_plane_dmabuf(
    const struct wlr_scene_buffer* scene_buffer, struct wlr_dmabuf_attributes* attribs
) {
  struct wlr_buffer* buffer = scene_buffer->buffer != NULL ? scene_buffer_scanout_buffer(scene_buffer) : NULL;
  return buffer != NULL && wlr_buffer_get_dmabuf(buffer, attribs);
}

// The same, locked, and without an alpha channel when what the plane shows of it is opaque.
static struct wlr_buffer* scene_buffer_lock_for_plane(struct wlr_scene_buffer* scene_buffer, bool opaque) {
  struct wlr_buffer* buffer = scene_buffer_scanout_buffer(scene_buffer);
  if (buffer == NULL) {
    return NULL;
  }
  struct wlr_buffer* view = opaque ? format_view_lock(buffer, false) : NULL;
  return view != NULL ? view : wlr_buffer_lock(buffer);
}

// The compositor's libliftoff interposer defines it; absent in other programs that link the scene.
bool andromeda_liftoff_take_composited(void) __attribute__((weak));

// Why no plane can show the buffer as a composite draws it, or WLR_SCENE_DIRECT_SCANOUT_ACTIVE. Rounded corners are the
// caller's to judge.
static enum wlr_scene_direct_scanout_status plane_buffer_status(
    const struct wlr_scene_buffer* buffer, const struct wlr_output_state* state, const struct render_data* data
) {
  if (buffer->buffer == NULL || buffer->has_perspective) {
    return WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE;
  }
  if (!wlr_fbox_empty(&buffer->exact_box)) {
    return WLR_SCENE_DIRECT_SCANOUT_CROPPED;
  }
  if (buffer->transform != data->transform || !wlr_box_empty(&buffer->fill_box)) {
    return WLR_SCENE_DIRECT_SCANOUT_TRANSFORM;
  }
  if (buffer->opacity != 1 || buffer->tint[3] != 0.0f) {
    return WLR_SCENE_DIRECT_SCANOUT_EFFECTS;
  }
  if (!plane_converts_yuv_alike(buffer)
      || !color_management_is_scanout_allowed(output_pending_image_description(data->output->output, state), buffer)) {
    return WLR_SCENE_DIRECT_SCANOUT_COLOR;
  }
  if (scene_buffer_scanout_buffer(buffer) == NULL) {
    return WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE;
  }
  return WLR_SCENE_DIRECT_SCANOUT_ACTIVE;
}

// The box in buffer px a composite draws the entry's buffer in, and the part of the buffer a plane shows there. False
// when that scales the buffer. One up to a pixel larger (a client rounds a fractional size up) is cut, as the composite
// cuts it.
static bool plane_boxes(
    const struct render_list_entry* entry, const struct render_data* data, struct wlr_box* dst, struct wlr_fbox* src
) {
  const struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(entry->node);
  *dst = (struct wlr_box){.x = entry->x - data->logical.x, .y = entry->y - data->logical.y};
  scene_node_get_size(entry->node, &dst->width, &dst->height);
  transform_output_box(dst, data);
  *src = buffer->src_box;
  if (wlr_fbox_empty(src)) {
    *src = (struct wlr_fbox){.width = buffer->buffer->width, .height = buffer->buffer->height};
  }
  const struct wlr_fbox whole = {
      .x = round(src->x),
      .y = round(src->y),
      .width = round(src->x + src->width) - round(src->x),
      .height = round(src->y + src->height) - round(src->y),
  };
  const double extra_width = whole.width - dst->width;
  const double extra_height = whole.height - dst->height;
  const double cut = data->transform == WL_OUTPUT_TRANSFORM_NORMAL ? 1.0 : 0.0;
  if (extra_width < 0.0 || extra_width > cut || extra_height < 0.0 || extra_height > cut) {
    return false;
  }
  *src = (struct wlr_fbox){whole.x, whole.y, dst->width, dst->height};
  return true;
}

static bool plane_tests_equal(const struct wlr_scene_plane_test* a, const struct wlr_scene_plane_test* b) {
  return a->layout == b->layout
      && a->window == b->window
      && a->video == b->video
      && wlr_box_equal(&a->dst, &b->dst)
      && wlr_fbox_equal(&a->src, &b->src)
      && a->format == b->format
      && a->modifier == b->modifier
      && a->video_format == b->video_format
      && a->video_modifier == b->video_modifier
      && a->picture_format == b->picture_format
      && a->picture_modifier == b->picture_modifier
      && a->cursor_width == b->cursor_width
      && a->cursor_height == b->cursor_height
      && a->scanned == b->scanned;
}

// Fills what decides, beside the window's own layers, whether the display takes a frame.
static void plane_test_surroundings(
    struct wlr_scene_plane_test* test, const struct wlr_scene_output* scene_output, struct wlr_buffer* picture
) {
  struct wlr_dmabuf_attributes dmabuf;
  if (wlr_buffer_get_dmabuf(picture, &dmabuf)) {
    test->picture_format = dmabuf.format;
    test->picture_modifier = dmabuf.modifier;
  }
  const struct wlr_output_cursor* cursor = scene_output->output->hardware_cursor;
  if (cursor != NULL && cursor->enabled && cursor->visible) {
    test->cursor_width = (int)cursor->width;
    test->cursor_height = (int)cursor->height;
  }
  const struct wlr_scene_output* other;
  wl_list_for_each(other, &scene_output->scene->outputs, link) {
    if (other->output->enabled) {
      test->scanned += (uint64_t)other->output->width * other->output->height * (other->output->refresh / 1000);
    }
  }
}

// Whether the display takes `pending`, which has layers. wlroots 0.20 (DRM, libliftoff) sets layer->accepted only on a
// real commit, so a passing test is the answer here; the commit handler checks accepted afterwards.
static bool plane_test_passes(
    struct wlr_scene_output* scene_output, const struct wlr_output_state* pending,
    const struct wlr_scene_plane_test* test
) {
  if (plane_tests_equal(&scene_output->plane_tested, test) && scene_output->plane_untested_frames < 120) {
    scene_output->plane_untested_frames++;
    return true;
  }
  if (andromeda_liftoff_take_composited != NULL) {
    andromeda_liftoff_take_composited();
  }
  // libliftoff passes a test that leaves a layer to composition; that frame would lose the layer.
  if (!wlr_output_test_state(scene_output->output, pending)
      || (andromeda_liftoff_take_composited != NULL && andromeda_liftoff_take_composited())) {
    scene_output->plane_tested.window = NULL;
    return false;
  }
  scene_output->plane_tested = *test;
  scene_output->plane_untested_frames = 0;
  return true;
}

static void scene_buffer_send_scanout_feedback(struct wlr_scene_output* scene_output, struct wlr_scene_buffer* buffer) {
  if (buffer->primary_output != scene_output) {
    return;
  }
  const struct wlr_linux_dmabuf_feedback_v1_init_options options = {
      .main_renderer = scene_output->output->renderer,
      .scanout_primary_output = scene_output->output,
  };
  scene_buffer_send_dmabuf_feedback(scene_output->scene, buffer, &options);
}

static bool entry_is_opaque(const struct render_list_entry* entry, const struct render_data* data) {
  int width, height;
  scene_node_get_size(entry->node, &width, &height);
  pixman_region32_t region;
  pixman_region32_init(&region);
  scene_node_opaque_region(data->effects, entry->node, entry->x, entry->y, &region);
  const bool opaque = pixman_region32_contains_rectangle(
                          &region, &(pixman_box32_t){entry->x, entry->y, entry->x + width, entry->y + height}
                      )
      == PIXMAN_REGION_IN;
  pixman_region32_fini(&region);
  return opaque;
}

// With a layer, the entry goes on the primary plane under that layer, which shows what differs from its buffer: the
// caller checks that only nodes above hide it. `test` then describes the layout.
static enum scene_direct_scanout_result scene_entry_try_direct_scanout(
    const struct render_list_entry* entry, struct wlr_output_state* state, const struct render_data* data,
    struct wlr_output_layer_state* layer, size_t layers_len, const struct wlr_scene_plane_test* test,
    enum wlr_scene_direct_scanout_status* status
) {
  struct wlr_scene_output* scene_output = data->output;
  struct wlr_scene_node* node = entry->node;

  if (data->transient_effects || data->persistent_visible) {
    *status = WLR_SCENE_DIRECT_SCANOUT_EFFECTS;
    return SCANOUT_INELIGIBLE;
  }

  if (node->type != WLR_SCENE_NODE_BUFFER) {
    *status = WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE;
    return SCANOUT_INELIGIBLE;
  }
  // Direct scanout bypasses node->visible, so a node cropped by an ancestor
  // tree clip has to be composited instead. A no-op clip leaves the visible
  // region covering the whole node, which stays eligible.
  struct wlr_box node_box = {.x = entry->x, .y = entry->y};
  scene_node_get_size(node, &node_box.width, &node_box.height);

  pixman_region32_t node_region;
  pixman_region32_init_rect(&node_region, node_box.x, node_box.y, node_box.width, node_box.height);
  bool fully_visible = layer != NULL || pixman_region32_equal(&node_region, &node->visible);
  pixman_region32_fini(&node_region);
  if (!fully_visible) {
    *status = WLR_SCENE_DIRECT_SCANOUT_CROPPED;
    return SCANOUT_INELIGIBLE;
  }

  if (state->committed & (WLR_OUTPUT_STATE_MODE | WLR_OUTPUT_STATE_ENABLED | WLR_OUTPUT_STATE_RENDER_FORMAT)) {
    // Legacy DRM will explode if we try to modeset with a direct scanout buffer
    *status = WLR_SCENE_DIRECT_SCANOUT_MODESET;
    return SCANOUT_INELIGIBLE;
  }

  if (layer != NULL ? !overlay_scanout_allowed(scene_output->output, data->animation_render_locks)
                    : !wlr_output_is_direct_scanout_allowed(scene_output->output)) {
    // wlroots refuses for a render lock or a software cursor; the lock count tells them apart.
    *status = scene_output->output->attach_render_locks > 0 ? WLR_SCENE_DIRECT_SCANOUT_RENDER_LOCKED
                                                            : WLR_SCENE_DIRECT_SCANOUT_SOFTWARE_CURSOR;
    return SCANOUT_INELIGIBLE;
  }

  struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
  *status = plane_buffer_status(buffer, state, data);
  if (*status != WLR_SCENE_DIRECT_SCANOUT_ACTIVE) {
    return SCANOUT_INELIGIBLE;
  }
  if (layer == NULL && !fx_corner_radii_is_empty(&buffer->corners)) {
    *status = WLR_SCENE_DIRECT_SCANOUT_EFFECTS;
    return SCANOUT_INELIGIBLE;
  }

  // The native size of the buffer after any transform is applied
  int default_width = buffer->buffer->width;
  int default_height = buffer->buffer->height;
  wlr_output_transform_coords(buffer->transform, &default_width, &default_height);
  struct wlr_fbox default_box = {
      .width = default_width,
      .height = default_height,
  };

  // We want to ensure optimal buffer selection, but as direct-scanout can be enabled and disabled
  // on a frame-by-frame basis, we wait for a few frames to send the new format recommendations.
  // A window that takes and leaves a plane with every scroll gets them only after a rejected test.
  if (layer == NULL && scene_output->dmabuf_feedback_debounce >= DMABUF_FEEDBACK_DEBOUNCE_FRAMES) {
    scene_buffer_send_scanout_feedback(scene_output, buffer);
  }

  struct wlr_output_state pending;
  wlr_output_state_init(&pending);
  if (!wlr_output_state_copy(&pending, state)) {
    *status = WLR_SCENE_DIRECT_SCANOUT_REJECTED;
    return SCANOUT_CANDIDATE;
  }

  if (!wlr_fbox_empty(&buffer->src_box) && !wlr_fbox_equal(&buffer->src_box, &default_box)) {
    pending.buffer_src_box = buffer->src_box;
  }

  // Translate the position from scene coordinates to output coordinates
  pending.buffer_dst_box.x = entry->x - scene_output->x;
  pending.buffer_dst_box.y = entry->y - scene_output->y;

  scene_node_get_size(node, &pending.buffer_dst_box.width, &pending.buffer_dst_box.height);
  transform_output_box(&pending.buffer_dst_box, data);
  if (layer != NULL) {
    struct wlr_box dst;
    struct wlr_fbox src;
    if (plane_boxes(entry, data, &dst, &src)) {
      const struct wlr_fbox whole = {.width = buffer->buffer->width, .height = buffer->buffer->height};
      pending.buffer_src_box = wlr_fbox_equal(&src, &whole) ? (struct wlr_fbox){0} : src;
    }
  }

  // The picture above covers what is translucent.
  struct wlr_buffer* wlr_buffer = scene_buffer_lock_for_plane(buffer, layer != NULL || entry_is_opaque(entry, data));
  // FB_DAMAGE_CLIPS are in framebuffer coordinates; the scene damage is in output coordinates and matches only an
  // uncropped buffer at the origin. Else the whole framebuffer is damaged, or PSR2 selective update shows stale rows.
  const bool own_damage = !wlr_fbox_empty(&pending.buffer_src_box)
      || pending.buffer_dst_box.x != 0
      || pending.buffer_dst_box.y != 0
      || pending.buffer_dst_box.width != wlr_buffer->width
      || pending.buffer_dst_box.height != wlr_buffer->height;
  if (own_damage) {
    pixman_region32_t whole;
    pixman_region32_init_rect(&whole, 0, 0, wlr_buffer->width, wlr_buffer->height);
    wlr_output_state_set_damage(&pending, &whole);
    pixman_region32_fini(&whole);
  } else if (pending.committed & WLR_OUTPUT_STATE_DAMAGE) {
    // Whole-output redraws (zoom off, format change, scheduleFullFrame) land only in the damage ring.
    pixman_region32_union(&pending.damage, &pending.damage, &scene_output->damage_ring.current);
  }

  wlr_output_state_set_buffer(&pending, wlr_buffer);
  wlr_buffer_unlock(wlr_buffer);
  if (buffer->wait_timeline != NULL) {
    wlr_output_state_set_wait_timeline(&pending, buffer->wait_timeline, buffer->wait_point);
  }

  if (scene_output->out_timeline) {
    scene_output->out_point++;
    wlr_output_state_set_signal_timeline(&pending, scene_output->out_timeline, scene_output->out_point);
  }
  if (layer != NULL) {
    wlr_output_state_set_layers(&pending, layer, layers_len);
  }
  if (layer != NULL ? !plane_test_passes(scene_output, &pending, test)
                    : !wlr_output_test_state(scene_output->output, &pending)) {
    wlr_output_state_finish(&pending);
    *status = WLR_SCENE_DIRECT_SCANOUT_REJECTED;
    return SCANOUT_CANDIDATE;
  }

  if (own_damage && (state->committed & WLR_OUTPUT_STATE_DAMAGE)) {
    pixman_region32_copy(&scene_output->scanout_damage, &state->damage);
    scene_output->scanout_damage_buffer = pending.buffer;
  }
  wlr_output_state_copy(state, &pending);
  wlr_output_state_finish(&pending);

  struct wlr_scene_output_sample_event sample_event = {
      .output = scene_output,
      .direct_scanout = true,
      .release_timeline = data->output->out_timeline,
      .release_point = data->output->out_point,
  };
  wl_signal_emit_mutable(&buffer->events.output_sample, &sample_event);
  *status = WLR_SCENE_DIRECT_SCANOUT_ACTIVE;
  return SCANOUT_SUCCESS;
}

// A client buffer that covers the output exactly; *opaque tells whether it has no alpha anywhere.
static bool overlay_entry_covers_output(const struct render_list_entry* entry, const struct render_data* data, bool* opaque) {
  if (entry->node->type != WLR_SCENE_NODE_BUFFER || entry->x != data->logical.x || entry->y != data->logical.y) {
    return false;
  }
  int width, height;
  scene_node_get_size(entry->node, &width, &height);
  if (width != data->logical.width || height != data->logical.height) {
    return false;
  }
  *opaque = entry_is_opaque(entry, data);
  return true;
}

// A state carries every overlay layer that exists, bottom to top; one without a buffer is off.
static void scene_output_set_overlay_layers(struct wlr_scene_output* scene_output, struct wlr_output_state* state) {
  const bool video = scene_output->overlay_video_layer != NULL;
  wlr_output_state_set_layers(state, &scene_output->overlay_layer_states[video ? 0 : 1], video ? 2 : 1);
}

// The frame commits after its GPU submit returns, and wlr_output_state holds no lock on layer buffers: without these
// locks a client commit in between releases the buffer, and the client draws into it on screen.
static void scene_output_unlock_layer_buffers(struct wlr_scene_output* scene_output) {
  for (size_t i = 0; i < 2; i++) {
    wlr_buffer_unlock(scene_output->overlay_layer_states[i].buffer);
    scene_output->overlay_layer_states[i].buffer = NULL;
  }
}

static bool ensure_output_layer(struct wlr_scene_output* scene_output, struct wlr_output_layer** layer) {
  if (*layer == NULL) {
    *layer = wlr_output_layer_create(scene_output->output);
  }
  return *layer != NULL;
}

// The state of a layer that shows the entry's client buffer as it is; false when a composite would show it otherwise.
static bool plane_layer_state(
    const struct wlr_output_state* state, const struct render_data* data, const struct render_list_entry* entry,
    struct wlr_output_layer* layer, struct wlr_output_layer_state* out
) {
  struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(entry->node);
  if (plane_buffer_status(scene_buffer, state, data) != WLR_SCENE_DIRECT_SCANOUT_ACTIVE
      || !fx_corner_radii_is_empty(&scene_buffer->corners)) {
    return false;
  }
  *out = (struct wlr_output_layer_state){.layer = layer, .buffer = wlr_buffer_lock(scene_buffer_scanout_buffer(scene_buffer))};
  if (!plane_boxes(entry, data, &out->dst_box, &out->src_box)) {
    out->src_box = scene_buffer->src_box;
  }
  return true;
}

// How long a window keeps its plane after its last large change, and how close two such changes start it.
#define PLANE_HOLD_MS 2000
#define PLANE_START_MS 250
// How long a rejected test counts: what made it fail (bandwidth, another plane, the window's size) can pass.
#define PLANE_REFUSAL_MS 10000
// A plane saves the drawing of one of this many parts of the output at least, or it costs the display more than it
// saves.
#define PLANE_MIN_SHARE 8

static bool scene_buffer_moves(const struct wlr_scene_buffer* buffer, int64_t now_ms, bool on_plane) {
  const int64_t last = buffer->motion_ms[0];
  if (last == 0) {
    return false;
  }
  return on_plane ? now_ms - last < PLANE_HOLD_MS
                  : now_ms - last < PLANE_START_MS && last - buffer->motion_ms[1] < PLANE_START_MS;
}

static void plane_frame_init(struct plane_frame* planes) {
  *planes = (struct plane_frame){0};
  pixman_region32_init(&planes->clip);
  pixman_region32_init(&planes->draw);
  pixman_region32_init(&planes->punch);
}

static void plane_frame_finish(struct plane_frame* planes) {
  wlr_buffer_unlock(planes->picture);
  pixman_region32_fini(&planes->clip);
  pixman_region32_fini(&planes->draw);
  pixman_region32_fini(&planes->punch);
}

// The part of `region` (layout px) on the output, in buffer px.
static void
layout_to_buffer_region(pixman_region32_t* out, const pixman_region32_t* region, const struct render_data* data) {
  pixman_region32_copy(out, region);
  pixman_region32_translate(out, -data->logical.x, -data->logical.y);
  logical_to_buffer_coords(out, data, true);
  pixman_region32_intersect_rect(out, out, 0, 0, data->output->output->width, data->output->output->height);
}

// Adds the pixels (buffer px) the live blurs of list[0, len) read.
static void live_blur_reads(
    const struct render_list_entry* list, int len, const struct render_data* data, pixman_region32_t* reads
) {
  for (int i = 0; i < len; i++) {
    if (list[i].node->type != WLR_SCENE_NODE_BLUR || pixman_region32_empty(&list[i].node->visible)) {
      continue;
    }
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(list[i].node);
    if (blur_samples_cache(blur) || !blur_node_draws(blur, &data->blur_data)) {
      continue;
    }
    pixman_region32_t region;
    pixman_region32_init(&region);
    layout_to_buffer_region(&region, &list[i].node->visible, data);
    // The reach a redraw gives the node (should_blur_node_extend_damage): its kernel at its own strength, and its lens.
    struct blur_data own = data->blur_data;
    const struct blur_reads node_reads = blur_node_reads(blur, &own, data->scale);
    wlr_region_expand(&region, &region, node_reads.lens);
    int kernel = node_reads.blur;
    if (blur->glass.on) {
      // Role glass bends its backdrop inside its own box only (apply_blur_region).
      struct wlr_box box = {.x = list[i].x - data->logical.x, .y = list[i].y - data->logical.y};
      scene_node_get_size(list[i].node, &box.width, &box.height);
      transform_output_box(&box, data);
      pixman_region32_intersect_rect(&region, &region, box.x, box.y, box.width, box.height);
      // A probe's sample frame runs role glass's own kernel, also at a strength that leaves no blur.
      const struct blur_data role = blur_data_role_glass_live(&own);
      const int role_reach = blur_data_reach(&role);
      kernel = role_reach > kernel ? role_reach : kernel;
    }
    wlr_region_expand(&region, &region, kernel);
    pixman_region32_union(reads, reads, &region);
    pixman_region32_fini(&region);
  }
}

// Adds what a wlr_scene_output_picture_holds caller reads.
static void picture_reads(const struct wlr_scene_output* scene_output, pixman_region32_t* reads) {
  const struct wlr_box* box = &scene_output->plane_read;
  if (get_current_time_msec() < scene_output->plane_read_until_ms) {
    pixman_region32_union_rect(reads, reads, box->x, box->y, box->width, box->height);
  }
}

// Whether something other than the entries above `index` hides a part of it: a plane would show that part.
static bool entry_cropped(const struct render_list_entry* list, int index, const struct render_data* data) {
  const struct render_list_entry* entry = &list[index];
  int width, height;
  scene_node_get_size(entry->node, &width, &height);
  pixman_region32_t hidden;
  pixman_region32_init_rect(&hidden, entry->x, entry->y, width, height);
  pixman_region32_subtract(&hidden, &hidden, &entry->node->visible);
  for (int i = 0; i < index && pixman_region32_not_empty(&hidden); i++) {
    pixman_region32_t region;
    pixman_region32_init(&region);
    scene_node_opaque_region(data->effects, list[i].node, list[i].x, list[i].y, &region);
    pixman_region32_subtract(&hidden, &hidden, &region);
    pixman_region32_fini(&region);
  }
  const bool cropped = pixman_region32_not_empty(&hidden);
  pixman_region32_fini(&hidden);
  return cropped;
}

static void scene_entry_drawn_region(const struct render_list_entry* entry, pixman_region32_t* out);

// Adds whole pixels surely inside a box with rounded corners. Along each corner's arc that is the square whose far
// corner touches the arc.
static void
rounded_box_inside(const struct wlr_box* box, const struct fx_corner_radii corners, pixman_region32_t* out) {
  pixman_region32_t inside;
  pixman_region32_init_rect(&inside, box->x, box->y, box->width, box->height);
  const int right = box->x + box->width, bottom = box->y + box->height;
  const int radii[] = {corners.top_left, corners.top_right, corners.bottom_right, corners.bottom_left};
  for (int i = 0; i < 4; i++) {
    const int r = radii[i];
    if (r <= 0) {
      continue;
    }
    // 1 - 1/sqrt(2) of the radius, and the antialiased pixel.
    const int cut = (int)ceil(r * 0.2929) + 1;
    const bool at_right = i == 1 || i == 2, at_bottom = i >= 2;
    pixman_region32_t square, kept;
    pixman_region32_init_rect(&square, at_right ? right - r : box->x, at_bottom ? bottom - r : box->y, r, r);
    pixman_region32_init_rect(
        &kept, at_right ? right - r : box->x + cut, at_bottom ? bottom - r : box->y + cut, r > cut ? r - cut : 0,
        r > cut ? r - cut : 0
    );
    pixman_region32_subtract(&square, &square, &kept);
    pixman_region32_subtract(&inside, &inside, &square);
    pixman_region32_fini(&square);
    pixman_region32_fini(&kept);
  }
  pixman_region32_union(out, out, &inside);
  pixman_region32_fini(&inside);
}

// A large box inside `box`, the window's, where the window alone is on screen: no entry above it draws or reads there,
// and no clip or rounded corner cuts it. Every obstacle takes the side of the box that costs the least area.
static struct wlr_box plane_free_box(
    const struct render_list_entry* list, int index, const struct render_data* data, const struct wlr_box* box
) {
  const struct render_list_entry* window = &list[index];
  const struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(window->node);
  struct wlr_box layout = {.x = window->x, .y = window->y};
  scene_node_get_size(window->node, &layout.width, &layout.height);
  pixman_region32_t taken, part;
  pixman_region32_init_rect(&taken, layout.x, layout.y, layout.width, layout.height);
  pixman_region32_init(&part);
  pixman_region32_subtract(&taken, &taken, &window->node->visible);
  if (!fx_corner_radii_is_empty(&buffer->corners)) {
    struct wlr_box rounded = wlr_box_empty(&buffer->corner_box) ? layout : buffer->corner_box;
    if (!wlr_box_empty(&buffer->corner_box)) {
      rounded.x += layout.x;
      rounded.y += layout.y;
    }
    pixman_region32_t inside;
    pixman_region32_init(&inside);
    rounded_box_inside(&rounded, buffer->corners, &inside);
    pixman_region32_union_rect(&part, &part, layout.x, layout.y, layout.width, layout.height);
    pixman_region32_subtract(&part, &part, &inside);
    pixman_region32_union(&taken, &taken, &part);
    pixman_region32_fini(&inside);
  }
  for (int i = 0; i < index; i++) {
    if (list[i].node->type != WLR_SCENE_NODE_OPTIMIZED_BLUR) {
      scene_entry_drawn_region(&list[i], &part);
      pixman_region32_union(&taken, &taken, &part);
    }
  }
  layout_to_buffer_region(&taken, &taken, data);
  live_blur_reads(list, index, data, &taken);
  picture_reads(data->output, &taken);
  pixman_region32_fini(&part);

  const struct wlr_box screen = {.width = data->output->output->width, .height = data->output->output->height};
  struct wlr_box open;
  if (!wlr_box_intersection(&open, box, &screen)) {
    pixman_region32_fini(&taken);
    return (struct wlr_box){0};
  }
  int len = 0;
  const pixman_box32_t* obstacles = pixman_region32_rectangles(&taken, &len);
  for (int i = 0; i < len && !wlr_box_empty(&open); i++) {
    const pixman_box32_t* o = &obstacles[i];
    const int right = open.x + open.width, bottom = open.y + open.height;
    if (o->x1 >= right || o->x2 <= open.x || o->y1 >= bottom || o->y2 <= open.y) {
      continue;
    }
    const struct wlr_box sides[] = {
        {o->x2, open.y, right - o->x2, open.height},
        {open.x, open.y, o->x1 - open.x, open.height},
        {open.x, o->y2, open.width, bottom - o->y2},
        {open.x, open.y, open.width, o->y1 - open.y},
    };
    struct wlr_box best = {0};
    for (size_t side = 0; side < sizeof(sides) / sizeof(sides[0]); side++) {
      if (!wlr_box_empty(&sides[side])
          && (int64_t)sides[side].width * sides[side].height > (int64_t)best.width * best.height) {
        best = sides[side];
      }
    }
    open = best;
  }
  pixman_region32_fini(&taken);
  return open;
}

// The part of a window's box its buffer covers opaquely, without what its rounded corners take from it.
static void plane_opaque_region(
    const struct render_list_entry* entry, const struct render_data* data, bool square, pixman_region32_t* out
) {
  struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(entry->node);
  const struct fx_corner_radii corners = buffer->corners;
  if (square) {
    buffer->corners = (struct fx_corner_radii){0};
  }
  declared_opaque_region(entry->node, entry->x - data->logical.x, entry->y - data->logical.y, data, out);
  buffer->corners = corners;
}

static bool plane_area_pays(uint64_t area, const struct wlr_box* window, const struct wlr_output* output) {
  return area * PLANE_MIN_SHARE >= (uint64_t)output->width * output->height
      && area * 4 >= (uint64_t)window->width * window->height;
}

// Sets the regions of a frame that shows the part `open` of the window on a plane above the picture.
static void plane_over_regions(
    const struct render_list_entry* list, int len, int index, const struct render_data* data,
    const struct wlr_box* open, struct plane_frame* planes
) {
  const struct wlr_box* box = &planes->box;
  pixman_region32_t plane, hole, reads;
  pixman_region32_init_rect(&plane, open->x, open->y, open->width, open->height);
  pixman_region32_init(&hole);
  pixman_region32_init(&reads);
  plane_opaque_region(&list[index], data, false, &hole);
  pixman_region32_intersect(&hole, &hole, &plane);
  planes->opaque = pixman_region32_equal(&hole, &plane);
  if (pixman_region32_not_empty(&hole)) {
    // A live blur beside the window reads the pixels it covers.
    live_blur_reads(&list[index + 1], len - index - 1, data, &reads);
    pixman_region32_intersect(&reads, &reads, &hole);
    pixman_region32_subtract(&hole, &hole, &reads);
  }
  pixman_region32_union_rect(&planes->draw, &planes->draw, box->x, box->y, box->width, box->height);
  pixman_region32_subtract(&planes->draw, &planes->draw, &plane);
  pixman_region32_union(&planes->draw, &planes->draw, &reads);
  const struct wlr_output* output = data->output->output;
  pixman_region32_intersect_rect(&planes->draw, &planes->draw, 0, 0, output->width, output->height);
  pixman_region32_union_rect(&planes->clip, &planes->clip, 0, 0, output->width, output->height);
  pixman_region32_subtract(&planes->clip, &planes->clip, &hole);
  pixman_region32_fini(&plane);
  pixman_region32_fini(&hole);
  pixman_region32_fini(&reads);
}

// Sets the regions of a window under the picture. Returns how many of its pixels show there.
static uint64_t plane_under_regions(
    const struct render_list_entry* list, int len, const struct render_data* data, struct plane_frame* planes
) {
  const struct wlr_box* box = &planes->box;
  live_blur_reads(list, len, data, &planes->draw);
  picture_reads(data->output, &planes->draw);
  pixman_region32_intersect_rect(&planes->draw, &planes->draw, box->x, box->y, box->width, box->height);
  pixman_region32_t clear;
  pixman_region32_init_rect(&clear, box->x, box->y, box->width, box->height);
  if (planes->primary == planes->window) {
    pixman_region32_t square, rounded, translucent;
    pixman_region32_init(&square);
    pixman_region32_init(&rounded);
    pixman_region32_init(&translucent);
    plane_opaque_region(planes->window, data, true, &square);
    plane_opaque_region(planes->window, data, false, &rounded);
    pixman_region32_subtract(&translucent, &clear, &square);
    pixman_region32_union(&planes->draw, &planes->draw, &translucent);
    pixman_region32_subtract(&planes->punch, &square, &rounded);
    pixman_region32_subtract(&planes->punch, &planes->punch, &planes->draw);
    pixman_region32_fini(&square);
    pixman_region32_fini(&rounded);
    pixman_region32_fini(&translucent);
  }
  pixman_region32_subtract(&clear, &clear, &planes->draw);
  pixman_region32_subtract(&clear, &clear, &planes->punch);
  const struct wlr_output* output = data->output->output;
  const uint64_t area = region_area(&clear);
  const pixman_region32_t whole = {.extents = {0, 0, output->width, output->height}, .data = NULL};
  pixman_region32_subtract(&planes->clip, &whole, &clear);
  pixman_region32_fini(&clear);
  return area;
}

static bool picture_matches(const struct wlr_scene_output* scene_output, const struct plane_frame* planes) {
  return scene_output->plane_layout == planes->layout
      && scene_output->plane_nodes[0] == planes->window->node
      && scene_output->plane_nodes[1] == planes->primary->node;
}

// Adds to `damage` where the regions a picture is drawn by, or the content it shows of the window, changed.
static void picture_changes(
    const struct wlr_scene_output* scene_output, const struct plane_frame* planes, pixman_region32_t* damage
) {
  const pixman_region32_t* pairs[][2] = {
      {&scene_output->plane_clip, &planes->clip},
      {&scene_output->plane_draw, &planes->draw},
  };
  for (size_t i = 0; i < 2; i++) {
    if (pixman_region32_equal(pairs[i][0], pairs[i][1])) {
      continue;
    }
    for (int side = 0; side < 2; side++) {
      pixman_region32_t part;
      pixman_region32_init(&part);
      pixman_region32_subtract(&part, pairs[i][side], pairs[i][1 - side]);
      pixman_region32_union(damage, damage, &part);
      pixman_region32_fini(&part);
    }
  }
  pixman_region32_t content;
  pixman_region32_init(&content);
  pixman_region32_intersect(&content, &scene_output->plane_content, &planes->draw);
  pixman_region32_union(damage, damage, &content);
  pixman_region32_fini(&content);
}

// Whether the drawing of the picture is done. A frame that shows it again may have only the window's fence to wait for,
// and a picture whose commit was refused as busy has not been waited for yet.
static bool picture_finished(const struct wlr_scene_output* scene_output) {
  bool signalled = false;
  return scene_output->in_timeline == NULL
      || (wlr_drm_syncobj_timeline_check(scene_output->in_timeline, scene_output->plane_picture_point, 0, &signalled)
          && signalled);
}

// Whether the last drawn picture still shows everything this frame's picture would.
static bool picture_reusable(const struct wlr_scene_output* scene_output, const struct plane_frame* planes) {
  const struct wlr_buffer* picture = scene_output->plane_picture;
  if (picture == NULL
      || picture->width != scene_output->output->width
      || picture->height != scene_output->output->height
      || !picture_matches(scene_output, planes)
      || pixman_region32_not_empty(&scene_output->damage_ring.current)) {
    return false;
  }
  pixman_region32_t changed;
  pixman_region32_init(&changed);
  picture_changes(scene_output, planes, &changed);
  const bool same = pixman_region32_empty(&changed);
  pixman_region32_fini(&changed);
  return same && picture_finished(scene_output);
}

// Records what the buffer this frame draws holds (NULL: everything), and damages where that differs from the last one.
// Call it before the damage rings rotate.
static void scene_output_note_planes(struct wlr_scene_output* scene_output, const struct plane_frame* planes) {
  const struct wlr_box old_box = scene_output->plane_box;
  if (planes == NULL && scene_output->plane_layout == WLR_SCENE_PLANE_NONE) {
    return;
  }
  pixman_region32_t changed;
  pixman_region32_init(&changed);
  bool backdrop = true;
  if (planes != NULL && picture_matches(scene_output, planes)) {
    picture_changes(scene_output, planes, &changed);
    backdrop = scene_output->plane_content_backdrop
        || !pixman_region32_equal(&scene_output->plane_draw, &planes->draw)
        || !pixman_region32_equal(&scene_output->plane_clip, &planes->clip);
  } else {
    pixman_region32_copy(&changed, &scene_output->plane_content);
    if (scene_output->plane_layout != WLR_SCENE_PLANE_NONE) {
      pixman_region32_union_rect(&changed, &changed, old_box.x, old_box.y, old_box.width, old_box.height);
    }
    if (planes != NULL) {
      const struct wlr_box* box = &planes->box;
      pixman_region32_union_rect(&changed, &changed, box->x, box->y, box->width, box->height);
    }
    pixman_region32_intersect_rect(&changed, &changed, 0, 0, scene_output->output->width, scene_output->output->height);
  }
  wlr_damage_ring_add(&scene_output->damage_ring, &changed);
  scene_output_note_corners(scene_output, &changed, NULL);
  if (backdrop) {
    wlr_damage_ring_add(&scene_output->backdrop_damage_ring, &changed);
    pixman_region32_union(&scene_output->pending_backdrop_damage, &scene_output->pending_backdrop_damage, &changed);
  }
  pixman_region32_fini(&changed);

  scene_output->plane_layout = planes != NULL ? planes->layout : WLR_SCENE_PLANE_NONE;
  scene_output->plane_nodes[0] = planes != NULL ? planes->window->node : NULL;
  scene_output->plane_nodes[1] = planes != NULL ? planes->primary->node : NULL;
  if (planes != NULL) {
    scene_output->plane_box = planes->box;
    pixman_region32_copy(&scene_output->plane_clip, &planes->clip);
    pixman_region32_copy(&scene_output->plane_draw, &planes->draw);
  }
  pixman_region32_clear(&scene_output->plane_content);
  scene_output->plane_content_backdrop = false;
}

// Puts the picture on the primary plane and the window above it.
static enum wlr_scene_direct_scanout_status plane_over_try(
    struct wlr_output_state* state, const struct render_data* data, struct wlr_buffer* picture,
    const struct render_list_entry* window, const struct wlr_scene_plane_test* test
) {
  struct wlr_scene_output* scene_output = data->output;
  struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(window->node);
  struct wlr_output_state pending;
  wlr_output_state_init(&pending);
  if (!wlr_output_state_copy(&pending, state)) {
    return WLR_SCENE_DIRECT_SCANOUT_REJECTED;
  }
  wlr_output_state_set_buffer(&pending, picture);
  if (buffer->wait_timeline != NULL) {
    wlr_output_state_set_wait_timeline(&pending, buffer->wait_timeline, buffer->wait_point);
  }
  if (scene_output->out_timeline != NULL) {
    scene_output->out_point++;
    wlr_output_state_set_signal_timeline(&pending, scene_output->out_timeline, scene_output->out_point);
  }
  scene_output_set_overlay_layers(scene_output, &pending);
  const bool passed = plane_test_passes(scene_output, &pending, test);
  if (passed) {
    wlr_output_state_copy(state, &pending);
  }
  wlr_output_state_finish(&pending);
  return passed ? WLR_SCENE_DIRECT_SCANOUT_ACTIVE : WLR_SCENE_DIRECT_SCANOUT_REJECTED;
}

// The entry whose window gets a plane: the largest one that keeps changing, a plane it has kept against a somewhat
// larger one. -1 = none, and *refusal tells why.
static int plane_candidate(
    const struct wlr_scene_output* scene_output, const struct wlr_output_state* state, const struct render_data* data,
    const struct render_list_entry* list, int len, int64_t now_ms, const char** refusal
) {
  *refusal = "no window keeps changing";
  int best = -1;
  uint64_t best_area = (uint64_t)(data->logical.width * data->logical.height) / PLANE_MIN_SHARE;
  for (int i = 0; i < len; i++) {
    if (list[i].node->type != WLR_SCENE_NODE_BUFFER) {
      continue;
    }
    const struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(list[i].node);
    const bool on_plane = list[i].node == scene_output->plane_nodes[0];
    if (buffer->is_single_pixel_buffer
        || !scene_buffer_moves(buffer, now_ms, on_plane)
        || plane_buffer_status(buffer, state, data) != WLR_SCENE_DIRECT_SCANOUT_ACTIVE) {
      continue;
    }
    const uint64_t visible = region_area(&list[i].node->visible);
    const uint64_t area = on_plane ? visible * 3 / 2 : visible;
    if (area <= best_area) {
      continue;
    }
    // A plane may scale what covers the output; the edge between a scaled window and the picture would not match.
    struct wlr_box box;
    struct wlr_fbox src;
    bool opaque;
    if (!plane_boxes(&list[i], data, &box, &src) && !overlay_entry_covers_output(&list[i], data, &opaque)) {
      *refusal = "scaled";
      continue;
    }
    best = i;
    best_area = area;
  }
  return best;
}

// Whether the client's GPU is done with the buffer.
static bool scene_buffer_finished(const struct wlr_scene_buffer* buffer) {
  bool signalled = false;
  return buffer->wait_timeline == NULL
      || (wlr_drm_syncobj_timeline_check(buffer->wait_timeline, buffer->wait_point, 0, &signalled) && signalled);
}

static bool plane_rejected_matches(
    const struct wlr_scene_output* scene_output, const struct wlr_scene_buffer* buffer,
    const struct wlr_dmabuf_attributes* dmabuf
) {
  return scene_output->plane_rejected.window == &buffer->node
      && scene_output->plane_rejected.format == dmabuf->format
      && scene_output->plane_rejected.modifier == dmabuf->modifier
      && scene_output->plane_rejected.width == dmabuf->width
      && scene_output->plane_rejected.height == dmabuf->height;
}

// Each attempt costs several atomic test commits and a new plane search for the frame after it, and a format that the
// planes lack stays refused: 1 s until the next attempt, doubled up to 64 s.
static void scene_output_plane_rejected(
    struct wlr_scene_output* scene_output, const struct wlr_scene_buffer* buffer,
    const struct wlr_dmabuf_attributes* dmabuf, int64_t now_ms
) {
  const uint8_t times =
      plane_rejected_matches(scene_output, buffer, dmabuf) ? scene_output->plane_rejected.times : 0;
  scene_output->plane_rejected.window = &buffer->node;
  scene_output->plane_rejected.format = dmabuf->format;
  scene_output->plane_rejected.modifier = dmabuf->modifier;
  scene_output->plane_rejected.width = dmabuf->width;
  scene_output->plane_rejected.height = dmabuf->height;
  scene_output->plane_rejected.times = times < 6 ? times + 1 : 6;
  scene_output->plane_rejected.until_ms = now_ms + ((int64_t)1000 << times);
}

static bool scene_output_try_planes(
    struct wlr_scene_output* scene_output, struct wlr_output_state* state, const struct render_data* data,
    struct render_list_entry* list, int len, struct plane_frame* planes
) {
  struct wlr_output* output = scene_output->output;
  // Other backends may accept a layer and never show it (headless).
  if ((!wlr_output_is_drm(output) && !scene_output->planes_for_test)
      || output->swapchain == NULL
      || (output->swapchain->format.format != DRM_FORMAT_XRGB8888
          && output->swapchain->format.format != DRM_FORMAT_ARGB8888)) {
    scene_output->overlay_refusal = "backend or format";
    return false;
  }
  if (data->transient_effects || data->persistent_visible) {
    scene_output->overlay_refusal = "effects";
    return false;
  }
  if (!overlay_scanout_allowed(output, data->animation_render_locks)) {
    scene_output->overlay_refusal = output->attach_render_locks > 0 ? "render locked" : "software cursor";
    return false;
  }
  // A covering buffer with alpha above an opaque one (a maximized video) takes the video layer between the two planes,
  // when nothing between them draws.
  const int64_t now_ms = get_current_time_msec();
  int primary = len;
  int video = -1;
  for (int i = 0; i < len; i++) {
    bool opaque = false;
    if (overlay_entry_covers_output(&list[i], data, &opaque)) {
      if (opaque) {
        primary = i;
        break;
      }
      if (video < 0) {
        video = i;
      }
    }
  }
  if (primary == len
      || (video >= 0
          && !scene_buffer_moves(
              wlr_scene_buffer_from_node(list[video].node), now_ms, list[video].node == scene_output->plane_nodes[0]
          ))) {
    video = -1;
  }
  for (int i = video + 1; video >= 0 && i < primary; i++) {
    if (list[i].node->type != WLR_SCENE_NODE_OPTIMIZED_BLUR && !pixman_region32_empty(&list[i].node->visible)) {
      video = -1;
    }
  }
  struct wlr_dmabuf_attributes video_dmabuf = {0};
  if (video >= 0) {
    struct wlr_scene_buffer* video_buffer = wlr_scene_buffer_from_node(list[video].node);
    struct wlr_buffer* source = video_buffer->buffer != NULL ? scene_buffer_scanout_buffer(video_buffer) : NULL;
    if (scene_output->overlay_video_block > 0) {
      scene_output->overlay_video_block--;
    }
    if (source == NULL
        || !wlr_buffer_get_dmabuf(source, &video_dmabuf)
        || (scene_output->overlay_video_block > 0
            && video_dmabuf.format == scene_output->overlay_video_rejected_format
            && video_dmabuf.modifier == scene_output->overlay_video_rejected_modifier)) {
      video = -1;
    }
  }
  const char* refusal;
  const int index = video >= 0 ? video : plane_candidate(scene_output, state, data, list, len, now_ms, &refusal);
  if (index < 0) {
    scene_output->overlay_refusal = refusal;
    return false;
  }
  const struct render_list_entry* window = &list[index];
  struct wlr_scene_buffer* window_buffer = wlr_scene_buffer_from_node(window->node);
  struct wlr_dmabuf_attributes window_dmabuf;
  struct wlr_buffer* window_source = window_buffer->buffer != NULL ? scene_buffer_scanout_buffer(window_buffer) : NULL;
  if (window_source == NULL || !wlr_buffer_get_dmabuf(window_source, &window_dmabuf)) {
    scene_output->overlay_refusal = "no dmabuf";
    return false;
  }
  if (video < 0
      && now_ms < scene_output->plane_rejected.until_ms
      && plane_rejected_matches(scene_output, window_buffer, &window_dmabuf)) {
    scene_output->overlay_refusal = "test failed";
    return false;
  }
  planes->window = window;
  planes->primary = video >= 0 ? &list[primary] : window;
  struct wlr_scene_plane_test test = {.window = window->node};
  const bool scaled = !plane_boxes(window, data, &planes->box, &test.src);
  const struct wlr_box window_box = planes->box;
  const uint64_t window_area = (uint64_t)window_box.width * window_box.height;
  const bool over_refused =
      scene_output->plane_over_refused == window->node && now_ms < scene_output->plane_over_refused_until_ms;
  struct wlr_box open = {0};
  if (video < 0 && !over_refused) {
    open = plane_free_box(list, index, data, &window_box);
    if (scaled && !wlr_box_equal(&open, &window_box)) {
      open = (struct wlr_box){0};
    }
  }
  const uint64_t open_area = wlr_box_empty(&open) ? 0 : (uint64_t)open.width * open.height;
  bool over = plane_area_pays(open_area, &window_box, output);
  // A plane above the picture keeps the picture opaque, but the picture draws what the plane leaves of the window and
  // follows every change there. One under it shows the whole window, also where something lies on its middle.
  if ((!over || open_area < window_area)
      && window_box.x >= 0
      && window_box.y >= 0
      && window_box.x + window_box.width <= output->width
      && window_box.y + window_box.height <= output->height
      && !entry_cropped(list, index, data)
      && (video < 0 || !entry_cropped(list, primary, data))) {
    const uint64_t under_area = plane_under_regions(list, len, data, planes);
    if (plane_area_pays(under_area, &window_box, output) && under_area > open_area) {
      over = false;
      planes->layout = WLR_SCENE_PLANE_UNDER;
    } else {
      pixman_region32_clear(&planes->clip);
      pixman_region32_clear(&planes->draw);
      pixman_region32_clear(&planes->punch);
    }
  }
  if (over) {
    planes->layout = WLR_SCENE_PLANE_OVER;
    plane_over_regions(list, len, index, data, &open, planes);
    planes->box = open;
    if (!scaled) {
      test.src.x += open.x - window_box.x;
      test.src.y += open.y - window_box.y;
      test.src.width = open.width;
      test.src.height = open.height;
    }
  }
  test.layout = planes->layout;
  test.dst = planes->box;
  if (planes->layout == WLR_SCENE_PLANE_NONE) {
    scene_output->overlay_refusal = over_refused ? "test failed" : "translucent or covered";
    if (over_refused) {
      scene_output->plane_over_refused = NULL;
      scene_output_plane_rejected(scene_output, window_buffer, &window_dmabuf, now_ms);
    }
    return false;
  }
  struct wlr_buffer* shown =
      scene_buffer_lock_for_plane(wlr_scene_buffer_from_node(planes->primary->node), !over || planes->opaque);
  struct wlr_dmabuf_attributes dmabuf;
  const bool has_dmabuf = shown != NULL && wlr_buffer_get_dmabuf(shown, &dmabuf);
  wlr_buffer_unlock(shown);
  if (!has_dmabuf) {
    scene_output->overlay_refusal = "no dmabuf";
    return false;
  }
  test.format = dmabuf.format;
  test.modifier = dmabuf.modifier;
  if (video >= 0) {
    test.video = window->node;
    test.video_format = video_dmabuf.format;
    test.video_modifier = video_dmabuf.modifier;
  }

  if (!ensure_output_layer(scene_output, &scene_output->overlay_layer)
      || (video >= 0 && !ensure_output_layer(scene_output, &scene_output->overlay_video_layer))) {
    scene_output->overlay_refusal = "layer create";
    return false;
  }
  // The state of a frame that composites after all names every layer too.
  struct wlr_output_layer_state* layers = scene_output->overlay_layer_states;
  layers[0] = (struct wlr_output_layer_state){.layer = scene_output->overlay_video_layer};
  layers[1] = (struct wlr_output_layer_state){.layer = scene_output->overlay_layer};
  scene_output_set_overlay_layers(scene_output, state);
  // A commit has one in-fence, the primary buffer's; only a picture drawn for it can wait for the video as well.
  const bool reuse = picture_reusable(scene_output, planes) && (video < 0 || scene_buffer_finished(window_buffer));
  if (!reuse && !wlr_output_configure_primary_swapchain(output, state, &output->swapchain)) {
    scene_output->overlay_refusal = "swapchain configure";
    return false;
  }
  planes->picture = reuse ? wlr_buffer_lock(scene_output->plane_picture) : wlr_swapchain_acquire(output->swapchain);
  if (planes->picture == NULL) {
    scene_output->overlay_refusal = "swapchain acquire";
    return false;
  }
  plane_test_surroundings(&test, scene_output, planes->picture);
  if (video >= 0 && !plane_layer_state(state, data, window, scene_output->overlay_video_layer, &layers[0])) {
    scene_output->overlay_refusal = "video layer";
    return false;
  }
  if (over) {
    layers[1] = (struct wlr_output_layer_state){
        .layer = scene_output->overlay_layer,
        .buffer = scene_buffer_lock_for_plane(window_buffer, planes->opaque),
        .src_box = test.src,
        .dst_box = planes->box,
    };
  } else {
    layers[1] = (struct wlr_output_layer_state){
        .layer = scene_output->overlay_layer,
        .buffer = format_view_lock(planes->picture, true),
        .dst_box = {.width = output->width, .height = output->height},
    };
    if (layers[1].buffer == NULL) {
      scene_output_unlock_layer_buffers(scene_output);
      scene_output->overlay_refusal = "no alpha view";
      return false;
    }
  }
  const size_t first_layer = scene_output->overlay_video_layer != NULL ? 0 : 1;
  enum wlr_scene_direct_scanout_status status;
  for (;;) {
    if (over) {
      status = plane_over_try(state, data, planes->picture, window, &test);
    } else {
      scene_entry_try_direct_scanout(
          planes->primary, state, data, &layers[first_layer], 2 - first_layer, &test, &status
      );
    }
    if (status != WLR_SCENE_DIRECT_SCANOUT_REJECTED || scene_output->overlay_modeset_tried || video >= 0) {
      break;
    }
    // i915 recomputes the display clock (CDCLK) when a plane first turns on; a firmware clock kept by fastboot then
    // differs, and only a modeset may change it. One blocking modeset per output settles it, usually lower.
    scene_output->overlay_modeset_tried = true;
    state->allow_reconfiguration = true;
    wlr_log(WLR_INFO, "overlay plane: one try with a modeset, which may settle the display clock");
  }
  if (status != WLR_SCENE_DIRECT_SCANOUT_ACTIVE) {
    state->allow_reconfiguration = false;
    scene_output_unlock_layer_buffers(scene_output);
    if (status == WLR_SCENE_DIRECT_SCANOUT_REJECTED && video >= 0) {
      // Often the planes take no such buffer (Skylake sprites lack 10-bit formats with alpha); the cause may also
      // pass, so the video retries the layer after a while.
      scene_output_block_video(scene_output, VIDEO_BLOCK_ATTEMPTS, video_dmabuf.format, video_dmabuf.modifier);
    } else if (status == WLR_SCENE_DIRECT_SCANOUT_REJECTED) {
      window_buffer->plane_feedback = true;
      scene_buffer_send_scanout_feedback(scene_output, window_buffer);
      if (over) {
        scene_output->plane_over_refused = window->node;
        scene_output->plane_over_refused_until_ms = now_ms + PLANE_REFUSAL_MS;
      } else {
        scene_output_plane_rejected(scene_output, window_buffer, &window_dmabuf, now_ms);
      }
    }
    static const char* const reasons[] = {
        [WLR_SCENE_DIRECT_SCANOUT_EFFECTS] = "effects",
        [WLR_SCENE_DIRECT_SCANOUT_COLOR] = "color",
        [WLR_SCENE_DIRECT_SCANOUT_TRANSFORM] = "transform",
        [WLR_SCENE_DIRECT_SCANOUT_MODESET] = "modeset",
        [WLR_SCENE_DIRECT_SCANOUT_RENDER_LOCKED] = "render locked",
        [WLR_SCENE_DIRECT_SCANOUT_SOFTWARE_CURSOR] = "software cursor",
        [WLR_SCENE_DIRECT_SCANOUT_REJECTED] = "test failed",
    };
    scene_output->overlay_refusal = (size_t)status < sizeof(reasons) / sizeof(reasons[0]) && reasons[status] != NULL
        ? reasons[status]
        : "primary plane ineligible";
    return false;
  }
  if (window != planes->primary || over) {
    struct wlr_scene_output_sample_event sample_event = {
        .output = scene_output,
        .direct_scanout = true,
        .release_timeline = scene_output->out_timeline,
        .release_point = scene_output->out_point,
    };
    wl_signal_emit_mutable(&window_buffer->events.output_sample, &sample_event);
  }
  scene_output->plane_rejected.times = 0;
  scene_output->plane_picture_reused = reuse;
  if (reuse) {
    pixman_region32_clear(&scene_output->plane_content);
    scene_output->plane_content_backdrop = false;
  }
  scene_output->overlay_refusal = over ? "active, window above" : video >= 0 ? "active, video layer" : "active";
  return true;
}

bool wlr_scene_output_needs_frame(struct wlr_scene_output* scene_output) {
  return scene_output->output->needs_frame
      || !pixman_region32_empty(&scene_output->pending_commit_damage)
      || scene_output->gamma_lut_changed;
}

static bool should_blur_node_extend_damage(
    struct wlr_scene_node* node, struct fx_gles_render_pass* fx_pass, struct blur_data* blur_data,
    const struct render_data* data, struct blur_reads* reads
) {
  *reads = (struct blur_reads){0};
  switch (node->type) {
  case WLR_SCENE_NODE_BLUR:;
    struct wlr_scene_blur* blur_node = wlr_scene_blur_from_node(node);
    // No artifact prevention needed when the blur comes whole from a cache: the optimized blur at strength 1, the
    // strength cache (fx_pass.c strength_blur) below it.
    if (blur_samples_cache(blur_node)) {
      fx_pass->has_blur = true;
      return false;
    }
    // The node's own strength: no more blur is drawn than it needs. Damage grows by the lens reach too: a partial
    // redraw (the pointer) must not bend in last frame's composite of the glass's own content.
    const struct blur_reads node_reads = blur_node_reads(blur_node, blur_data, data->scale);
    // A probe-only node draws only on the frames its probe samples; between them it needs no offscreen buffers. On a
    // sample frame it widens damage like any blur, so the kernel fringe holds this frame's backdrop.
    if (blur_node->probe_only
        && (blur_node->backdrop_probe == NULL || !fx_backdrop_probe_due(blur_node->backdrop_probe))) {
      return false;
    }
    if (blur_node->probe_only) {
      fx_pass->has_blur = true;
      break;
    }
    reads->lens = node_reads.lens;
    if (!is_scene_blur_enabled(blur_data) && blur_node_is_glass(blur_node)) {
      fx_pass->has_blur = true;
      return reads->lens > 0;
    }
    break;
  case WLR_SCENE_NODE_OPTIMIZED_BLUR:;
    struct wlr_scene_optimized_blur* optimized_node = wlr_scene_optimized_blur_from_node(node);
    if (!optimized_blur_needs_render(optimized_node)) {
      return false;
    }
    // The cache draws nothing on the output and renders its source anew, except inside an animated layer.
    if (!data->transient_effects && !data->persistent_visible) {
      fx_pass->has_blur = true;
      return false;
    }
    break;
  default:
    return false;
  }

  reads->blur = blur_data_reach(blur_data);
  return is_scene_blur_enabled(blur_data);
}

// Adds to `region` (buffer px) what a blur draws anew in `visible` when `region` under it changed: the blur changes
// within its reach, and a bent edge (outside `flat`) reads further.
static void spread_through_blur(
    pixman_region32_t* region, const struct blur_reads* reads, const pixman_region32_t* flat,
    const pixman_region32_t* visible
) {
  if (pixman_region32_empty(region)) {
    return;
  }
  pixman_region32_t spread;
  pixman_region32_init(&spread);
  wlr_region_expand(&spread, region, reads->blur);
  if (reads->lens > 0) {
    // The blur kernel is centred on the bent sample.
    pixman_region32_t bent;
    pixman_region32_init(&bent);
    wlr_region_expand(&bent, region, reads->blur + reads->lens);
    pixman_region32_subtract(&bent, &bent, flat);
    pixman_region32_union(&spread, &spread, &bent);
    pixman_region32_fini(&bent);
  }
  pixman_region32_intersect(&spread, &spread, visible);
  pixman_region32_union(region, region, &spread);
  pixman_region32_fini(&spread);
}

// full_damage: the pass draws everything, so only what changed since the last frame spreads.
static bool apply_blur_region(
    const struct render_list_entry* entry, const struct blur_reads* reads, bool full_damage,
    struct render_data* render_data, struct wlr_output_state* output_state, pixman_region32_t* backdrop,
    pixman_region32_t* blur_padding_region
) {
  struct wlr_scene_node* node = entry->node;
  bool should_compensate_blur = false;
  pixman_region32_t flat;
  struct wlr_box glass_box;
  const bool role_glass = entry_glass_flat(entry, render_data, &flat, &glass_box);

  pixman_region32_t node_visible_region;
  pixman_region32_init(&node_visible_region);
  pixman_region32_copy(&node_visible_region, &node->visible);
  pixman_region32_translate(&node_visible_region, -render_data->output->x, -render_data->output->y);
  logical_to_buffer_coords(&node_visible_region, render_data, false);

  spread_through_blur(&render_data->output->pending_backdrop_damage, reads, &flat, &node_visible_region);
  if (full_damage) {
    pixman_region32_fini(&flat);
    pixman_region32_fini(&node_visible_region);
    return false;
  }

  // The damage under a blur holds what the blurs below it redraw: it reads their pixels too. Any other damage only
  // uncovers the blur as it was.
  spread_through_blur(backdrop, reads, &flat, &node_visible_region);
  pixman_region32_t expanded_damage;
  pixman_region32_init(&expanded_damage);
  pixman_region32_union(&expanded_damage, backdrop, &render_data->damage);

  pixman_region32_t intersection;
  pixman_region32_init(&intersection);
  if (pixman_region32_intersect(&intersection, &expanded_damage, &node_visible_region)) {
    struct wlr_output* output = render_data->output->output;
    pixman_region32_intersect_rect(&intersection, &intersection, 0, 0, output->width, output->height);
  }

  if (!pixman_region32_empty(&intersection)) {
    should_compensate_blur = true;

    // Expand the render damage to re-render surrounding blur nodes
    pixman_region32_union(&render_data->damage, &render_data->damage, &intersection);
    // Also make sure that the backend also knows about the new
    // damage. Very important
    output_state->committed |= WLR_OUTPUT_STATE_DAMAGE;
    pixman_region32_union(&output_state->damage, &output_state->damage, &intersection);

    // Expand it once more to get the blur padding region
    // which is key for artifact removal :)
    fx_glass_expand_reads(&intersection, &flat, reads->lens, role_glass ? &glass_box : NULL);
    wlr_region_expand(&intersection, &intersection, reads->blur);
    // Don't re-add already added rectangles
    pixman_region32_subtract(&intersection, &intersection, blur_padding_region);
    pixman_region32_union(blur_padding_region, blur_padding_region, &intersection);
  }

  pixman_region32_fini(&flat);
  pixman_region32_fini(&intersection);
  pixman_region32_fini(&expanded_damage);
  pixman_region32_fini(&node_visible_region);
  return should_compensate_blur;
}

bool wlr_scene_output_commit(
    struct wlr_scene_output* scene_output, const struct wlr_scene_output_state_options* options
) {
  if (!wlr_scene_output_needs_frame(scene_output)) {
    return true;
  }

  bool ok = false;
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  if (!wlr_scene_output_build_state(scene_output, &state, options)) {
    goto out;
  }

  ok = wlr_output_commit_state(scene_output->output, &state);
  if (!ok) {
    goto out;
  }

out:
  wlr_output_state_finish(&state);
  return ok;
}

static void scene_output_state_attempt_gamma(struct wlr_scene_output* scene_output, struct wlr_output_state* state) {
  if (!scene_output->gamma_lut_changed) {
    return;
  }

  struct wlr_output_state gamma_pending = {0};
  if (!wlr_output_state_copy(&gamma_pending, state)) {
    return;
  }

  wlr_output_state_set_color_transform(&gamma_pending, scene_output->gamma_lut_color_transform);
  scene_output->gamma_lut_changed = false;

  if (!wlr_output_test_state(scene_output->output, &gamma_pending)) {
    wlr_gamma_control_v1_send_failed_and_destroy(scene_output->gamma_lut);

    scene_output->gamma_lut = NULL;
    wlr_color_transform_unref(scene_output->gamma_lut_color_transform);
    scene_output->gamma_lut_color_transform = NULL;
    wlr_output_state_finish(&gamma_pending);
    return;
  }

  wlr_output_state_copy(state, &gamma_pending);
  wlr_output_state_finish(&gamma_pending);
}

static bool scene_output_combine_color_transforms(
    struct wlr_scene_output* scene_output, struct wlr_color_transform* supplied,
    const struct wlr_output_image_description* img_desc, struct wlr_color_transform* gamma_lut
) {
  bool result = false;
  struct wlr_color_transform* color_matrix = NULL;
  struct wlr_color_transform* inv_eotf = NULL;
  struct wlr_color_transform* user_gamma = NULL;

  if (img_desc != NULL) {
    assert(supplied == NULL);
    struct wlr_color_primaries primaries_srgb;
    wlr_color_primaries_from_named(&primaries_srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
    struct wlr_color_primaries primaries;
    wlr_color_primaries_from_named(&primaries, img_desc->primaries);
    float matrix[9];
    wlr_color_primaries_transform_absolute_colorimetric(&primaries_srgb, &primaries, matrix);
    if (scene_output_hdr_white_point_active(scene_output, img_desc)) {
      float white_point_matrix[9];
      color_transform_sdr_white_point_matrix(white_point_matrix, scene_output->hdr_white_point);
      wlr_matrix_multiply(matrix, matrix, white_point_matrix);
    }

    struct wlr_color_luminances srgb_lum, dst_lum;
    wlr_color_transfer_function_get_default_luminance(WLR_COLOR_TRANSFER_FUNCTION_SRGB, &srgb_lum);
    wlr_color_transfer_function_get_default_luminance(img_desc->transfer_function, &dst_lum);
    if (img_desc->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ && scene_output->sdr_white_level > 0.0f) {
      dst_lum.reference = scene_output->sdr_white_level;
    }
    float luminance_multiplier = get_luminance_multiplier(&srgb_lum, &dst_lum);
    for (int i = 0; i < 9; ++i) {
      matrix[i] *= luminance_multiplier;
    }

    color_matrix = wlr_color_transform_init_matrix(matrix);
    inv_eotf = wlr_color_transform_init_linear_to_inverse_eotf(img_desc->transfer_function);
    if (color_matrix == NULL || inv_eotf == NULL) {
      goto cleanup_transforms;
    }
  } else if (supplied != NULL) {
    inv_eotf = wlr_color_transform_ref(supplied);
  } else if (gamma_lut != NULL) {
    // A software gamma LUT consumes encoded sRGB. Ordinary SDR composition
    // keeps its encoded blending path when no output transform is needed.
    inv_eotf = wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_SRGB);
    if (inv_eotf == NULL) {
      goto cleanup_transforms;
    }
  }

  if (gamma_lut != NULL) {
    user_gamma = wlr_color_transform_ref(gamma_lut);
  }

  struct wlr_color_transform* combined;
  struct wlr_color_transform* transforms[] = {
      color_matrix,
      inv_eotf,
      user_gamma,
  };
  const size_t transforms_len = sizeof(transforms) / sizeof(transforms[0]);
  if (!color_transform_compose(&combined, transforms, transforms_len)) {
    goto cleanup_transforms;
  }

  wlr_color_transform_unref(scene_output->prev_gamma_lut_color_transform);
  scene_output->prev_gamma_lut_color_transform = gamma_lut ? wlr_color_transform_ref(gamma_lut) : NULL;
  wlr_color_transform_unref(scene_output->prev_supplied_color_transform);
  scene_output->prev_supplied_color_transform = supplied ? wlr_color_transform_ref(supplied) : NULL;
  wlr_color_transform_unref(scene_output->combined_color_transform);
  scene_output->combined_color_transform = combined;
  scene_output->color_transform_dirty = false;

  result = true;

cleanup_transforms:
  wlr_color_transform_unref(color_matrix);
  wlr_color_transform_unref(inv_eotf);
  wlr_color_transform_unref(user_gamma);
  return result;
}

// Adds `box` (buffer coordinates) to the output's damage without scheduling a
// frame: this runs inside build_state, where a schedule would loop.
static void scene_output_damage_box_quiet(struct wlr_scene_output* scene_output, const struct wlr_box* box) {
  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, box->x, box->y, box->width, box->height);
  pixman_region32_intersect_rect(&damage, &damage, 0, 0, scene_output->output->width, scene_output->output->height);
  wlr_damage_ring_add(&scene_output->damage_ring, &damage);
  wlr_damage_ring_add(&scene_output->backdrop_damage_ring, &damage);
  scene_output_note_corners(scene_output, &damage, NULL);
  pixman_region32_union(&scene_output->pending_commit_damage, &scene_output->pending_commit_damage, &damage);
  pixman_region32_union(&scene_output->pending_backdrop_damage, &scene_output->pending_backdrop_damage, &damage);
  pixman_region32_fini(&damage);
}

// Transforms an output-local logical box to buffer coordinates, clipped to the
// buffer so commit and render damage stay inside it. False when nothing is left.
static bool effect_buffer_box(struct wlr_box* box, const struct render_data* data) {
  if (box->width <= 0 || box->height <= 0) {
    return false;
  }
  transform_output_box(box, data);
  struct wlr_box buffer_box = {.width = data->trans_width, .height = data->trans_height};
  if (data->transform & WL_OUTPUT_TRANSFORM_90) {
    buffer_box.width = data->trans_height;
    buffer_box.height = data->trans_width;
  }
  return wlr_box_intersection(box, box, &buffer_box);
}

// The drawn box of a persistent effect, in buffer coordinates: node bounds plus expand.
static bool
persistent_effect_box(struct scene_animation* animation, const struct render_data* data, struct wlr_box* box) {
  int lx, ly;
  if (!animation->persistent || !wlr_scene_node_coords(animation->node, &lx, &ly)) {
    return false;
  }
  pixman_region32_t bounds;
  pixman_region32_init(&bounds);
  scene_node_bounds(animation->node, lx, ly, &bounds);
  if (pixman_region32_empty(&bounds)) {
    pixman_region32_fini(&bounds);
    return false;
  }
  const int expand = animation_expand(animation);
  wlr_region_expand(&bounds, &bounds, expand);
  int rx, ry;
  // The light is drawn from this box's result, so damage over either covers both.
  if (animation->light != NULL && wlr_scene_node_coords(&animation->light->rect->node, &rx, &ry)) {
    const struct wlr_scene_rect* rect = animation->light->rect;
    pixman_region32_union_rect(&bounds, &bounds, rx, ry, rect->width, rect->height);
  }
  const pixman_box32_t* extents = pixman_region32_extents(&bounds);
  *box = (struct wlr_box){
      .x = extents->x1 - data->logical.x,
      .y = extents->y1 - data->logical.y,
      .width = extents->x2 - extents->x1,
      .height = extents->y2 - extents->y1,
  };
  pixman_region32_fini(&bounds);
  return effect_buffer_box(box, data);
}

// Adds `box` to `damage` when the region touches it without covering it.
// Returns true only on real growth.
static bool damage_grow_to_box(
    struct wlr_scene_output* scene_output, pixman_region32_t* damage, const struct wlr_box* box, bool commit
) {
  pixman_box32_t rect = {.x1 = box->x, .y1 = box->y, .x2 = box->x + box->width, .y2 = box->y + box->height};
  if (pixman_region32_contains_rectangle(damage, &rect) != PIXMAN_REGION_PART) {
    return false; // untouched, or already covered
  }
  pixman_region32_union_rect(damage, damage, box->x, box->y, box->width, box->height);
  if (commit) {
    scene_output_damage_box_quiet(scene_output, box);
  }
  return true;
}

// The capture copy without the excluded nodes is this buffer with them drawn over afterwards, so outside them the two
// compositions are the same pixels: redrawing the excluded boxes is enough. Effects, a workspace transition, a color
// transform (the copy converts only what the pass drew) and damage highlights need the whole output.
static void damage_capture_excluded(
    const struct wlr_scene_output_state_options* options, const struct fx_gles_render_pass* pass,
    struct render_data* data
) {
  bool whole = data->persistent_visible || data->transient_effects || options->workspace_from != NULL
      || pass->has_color_transform || data->output->scene->debug_damage_option == WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT;
  for (int i = 0; !whole && i < data->entry_count; i++) {
    struct wlr_scene_node* node = data->entries[i].node;
    if (!wlr_scene_node_capture_excluded(node)) {
      continue;
    }
    // An effect may draw past its node's box.
    whole = effect_over_node(node) != NULL;
    pixman_region32_t shown;
    pixman_region32_init(&shown);
    pixman_region32_copy(&shown, &node->visible);
    pixman_region32_translate(&shown, -data->logical.x, -data->logical.y);
    logical_to_buffer_coords(&shown, data, true);
    pixman_region32_union(&data->damage, &data->damage, &shown);
    pixman_region32_fini(&shown);
  }
  if (whole) {
    const struct wlr_buffer* target = pass->buffer->buffer;
    pixman_region32_union_rect(&data->damage, &data->damage, 0, 0, target->width, target->height);
  }
}

// Grows `damage` to cover every persistent effect box and output effect box
// it touches, and repeats until nothing grows: covering one box can reach
// another. A program may read any texel of its box, and its input only holds
// this frame's pixels where they were damaged. With `commit` the growth also
// reaches the damage ring and the commit damage.
static bool expand_damage_to_effects(
    struct wlr_scene_output* scene_output, struct scene_effects* effects,
    const struct scene_output_effects* output_effects, const struct render_data* data, pixman_region32_t* damage,
    bool commit
) {
  const bool persistent = effects != NULL && effects->persistent > 0;
  if (!persistent && !output_effects_active(output_effects)) {
    return false;
  }
  struct wlr_box screen_box = {0}, cursor_box = {0};
  if (output_effects != NULL && output_effects->screen != NULL) {
    screen_box = (struct wlr_box){.width = data->logical.width, .height = data->logical.height};
    effect_buffer_box(&screen_box, data);
  }
  if (output_effects != NULL && output_effects->cursor != NULL && output_effects->pointer_visible) {
    cursor_box = output_effects_cursor_box(output_effects, data->logical.width, data->logical.height);
    effect_buffer_box(&cursor_box, data);
  }
  bool grew_any = false;
  bool grew;
  do {
    grew = false;
    if (persistent) {
      struct scene_animation* animation;
      wl_list_for_each(animation, &effects->animations, link) {
        struct wlr_box box;
        if (persistent_effect_box(animation, data, &box)) {
          grew |= damage_grow_to_box(scene_output, damage, &box, commit);
        }
      }
    }
    if (!wlr_box_empty(&screen_box)) {
      grew |= damage_grow_to_box(scene_output, damage, &screen_box, commit);
    }
    if (!wlr_box_empty(&cursor_box)) {
      grew |= damage_grow_to_box(scene_output, damage, &cursor_box, commit);
    }
    grew_any |= grew;
  } while (grew);
  return grew_any;
}

static void render_background(
    struct wlr_render_pass* render_pass, const struct wlr_scene* scene, const struct wlr_buffer* buffer,
    const pixman_region32_t* clip, enum wlr_render_blend_mode blend_mode
) {
  wlr_render_pass_add_rect(
      render_pass,
      &(struct wlr_render_rect_options){
          .box = {.width = buffer->width, .height = buffer->height},
          .color =
              {
                  .r = scene->background_color[0],
                  .g = scene->background_color[1],
                  .b = scene->background_color[2],
                  .a = scene->background_color[3],
              },
          .blend_mode = blend_mode,
          .clip = clip,
      }
  );
}

// The layout region a render list entry draws into: its visible region grown by its effect margin, minus the hole a
// shadow, border or ring leaves inside its clipped box.
static void scene_entry_drawn_region(const struct render_list_entry* entry, pixman_region32_t* out) {
  struct wlr_scene_node* node = entry->node;
  wlr_region_expand(out, &node->visible, scene_node_effect_expand(node));
  if (node->type == WLR_SCENE_NODE_BUFFER) {
    const struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
    if (buffer->has_content_region) {
      pixman_region32_t content;
      pixman_region32_init(&content);
      pixman_region32_copy(&content, &buffer->content_region);
      pixman_region32_translate(&content, entry->x, entry->y);
      pixman_region32_intersect(out, out, &content);
      pixman_region32_fini(&content);
    }
  }
  const struct clipped_region* clip = NULL;
  if (node->type == WLR_SCENE_NODE_SHADOW) {
    clip = &wlr_scene_shadow_from_node(node)->clipped_region;
  } else if (node->type == WLR_SCENE_NODE_BORDER) {
    clip = &wlr_scene_border_from_node(node)->clipped_region;
  } else if (node->type == WLR_SCENE_NODE_RECT) {
    clip = &wlr_scene_rect_from_node(node)->clipped_region;
  }
  if (clip == NULL || wlr_box_empty(&clip->area)) {
    return;
  }
  struct wlr_box area = clip->area;
  area.x += entry->x;
  area.y += entry->y;
  pixman_region32_t hole;
  pixman_region32_init(&hole);
  rounded_box_inside(&area, clip->corners, &hole);
  pixman_region32_subtract(out, out, &hole);
  pixman_region32_fini(&hole);
}

// Each adaptive blur node samples the cached bottom-layer blur when no entry between it and the cache node (top to
// bottom in `list`) reaches under it, else the live content. A changed choice repaints the node.
static void scene_output_choose_blur_sources(
    struct wlr_scene_output* scene_output, const struct render_list_entry* list, int len, bool effects_expand
) {
  // New content alone moves no node. An effect's margin can grow without a node update.
  struct wlr_scene* scene = scene_output->scene;
  if (!effects_expand
      && scene->blur_choice.output == scene_output
      && scene->blur_choice.serial == scene->hit_serial
      && scene->blur_choice.len == len) {
    return;
  }
  scene->blur_choice.output = effects_expand ? NULL : scene_output;
  scene->blur_choice.serial = scene->hit_serial;
  scene->blur_choice.len = len;
  int cache = -1;
  for (int i = 0; i < len && cache < 0; i++) {
    if (list[i].node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
      cache = i;
    }
  }
  static int debug = -1;
  if (debug < 0) {
    const char* env = getenv("ANDROMEDA_BLUR_DEBUG");
    debug = env != NULL && strcmp(env, "1") == 0;
  }
  for (int i = 0; i < len; i++) {
    if (list[i].node->type != WLR_SCENE_NODE_BLUR) {
      continue;
    }
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(list[i].node);
    if (!blur->adaptive) {
      continue;
    }
    bool cached = cache > i;
    int blocker = -1;
    if (cached) {
      // Only content under the node itself blocks the cache: content in the kernel margin alone adds a faint edge halo,
      // and counting it made the CC top tiles blur live under the bar in every frame (2 live blurs, ~1 ms each).
      pixman_region32_t under;
      pixman_region32_init(&under);
      pixman_region32_copy(&under, &blur->node.visible);
      // Role glass draws inside its shape only, and its node keeps room around the shape for the edge. Content there
      // is beside the glass, like the margin.
      const struct fx_corner_radii* c = &blur->corners;
      const bool flared = c->top_left < 0 || c->top_right < 0 || c->bottom_left < 0 || c->bottom_right < 0;
      if (blur->glass.on
          && blur->liquid_exact.width > 0
          && !wlr_box_empty(&blur->liquid_box)
          && !flared
          && blur->liquid_merge.count == 0
          && blur->liquid_rotation == 0.0f
          && blur->shape_spread <= 0.0f) {
        pixman_region32_intersect_rect(
            &under, &under, list[i].x + blur->liquid_box.x, list[i].y + blur->liquid_box.y, blur->liquid_box.width,
            blur->liquid_box.height
        );
      } else if (blur->shape_spread > 0.0f
                 && fminf((float)blur->width, (float)blur->height) > 2.0f * blur->shape_spread) {
        // A distance map keeps its outline as far from its edges as it holds distances (kGlassShapeMargin).
        const int clear = (int)blur->shape_spread;
        pixman_region32_intersect_rect(
            &under, &under, list[i].x + clear, list[i].y + clear, blur->width - 2 * clear, blur->height - 2 * clear
        );
      }
      pixman_region32_t hit;
      pixman_region32_init(&hit);
      for (int j = i + 1; j < cache && cached; j++) {
        // Glass pieces of one surface do not see each other's glass: a sibling would force every piece of a panel to
        // blur live in every frame. No shadow blocks: its soft edge only darkens, and the bar island's shadow under the
        // CC top tiles made them blur live in every frame.
        const enum wlr_scene_node_type type = list[j].node->type;
        if (type == WLR_SCENE_NODE_SHADOW || (type == WLR_SCENE_NODE_BLUR && list[j].node->parent == blur->node.parent)) {
          continue;
        }
        scene_entry_drawn_region(&list[j], &hit);
        pixman_region32_intersect(&hit, &hit, &under);
        cached = pixman_region32_empty(&hit);
        blocker = cached ? -1 : j;
      }
      pixman_region32_fini(&hit);
      pixman_region32_fini(&under);
    }
    blur->use_cache = cached;
    const uint64_t bit = 1ull << scene_output->index;
    if (cached == ((blur->cached_outputs & bit) != 0)) {
      continue;
    }
    blur->cached_outputs ^= bit;
    if (debug) {
      const pixman_box32_t* b = pixman_region32_extents(&list[blocker >= 0 ? blocker : i].node->visible);
      wlr_log(WLR_INFO, "blur %dx%d at %d,%d: %s%s%d (%d,%d %dx%d)", blur->width, blur->height, list[i].x, list[i].y,
              cached ? "cached" : "live", blocker >= 0 ? ", under it node type " : ", cache index ",
              blocker >= 0 ? (int)list[blocker].node->type : cache, b->x1, b->y1, b->x2 - b->x1, b->y2 - b->y1);
    }
    pixman_region32_t damage;
    pixman_region32_init(&damage);
    pixman_region32_copy(&damage, &blur->node.visible);
    pixman_region32_translate(&damage, -scene_output->x, -scene_output->y);
    scale_region(&damage, scene_output->output->scale, true);
    output_to_buffer_coords(&damage, scene_output->output);
    scene_output_damage(scene_output, &damage);
    pixman_region32_fini(&damage);
  }
}

// Whether the picture on screen is this frame too: only the pointer's plane moved, or a client asked for a frame and
// drew nothing.
static bool scene_output_picture_stays(
    struct wlr_scene_output* scene_output, const struct wlr_output_state* state,
    const struct wlr_scene_output_state_options* options, const struct scene_effects* effects
) {
  const struct wlr_buffer* shown = scene_output->shown_picture;
  const struct wlr_output* output = scene_output->output;
  if (shown == NULL
      || state->committed != 0
      || shown->width != output->width
      || shown->height != output->height
      || pixman_region32_not_empty(&scene_output->pending_commit_damage)
      || pixman_region32_not_empty(&scene_output->damage_ring.current)) {
    return false;
  }
  if (options->buffer != NULL
      || options->swapchain != NULL
      || options->workspace_from != NULL
      || options->require_animation_success
      || options->capture_sdr
      || options->effect_capture_pending
      || options->hide_capture_excluded
      || options->color_transform != scene_output->prev_supplied_color_transform) {
    return false;
  }
  const struct scene_output_effects* output_effects = scene_output_effects_get(scene_output, false);
  const bool effects_run =
      effects != NULL && (effects->transient > 0 || effects->persistent > 0 || effects->bounded > 0);
  return !effects_run
      && !scene_output->output_effects_configured
      && (output_effects == NULL || !output_effects->capture_was_pending)
      && !scene_output->gamma_lut_changed
      && !scene_output->color_transform_dirty
      && scene_output->scene->debug_damage_option == WLR_SCENE_DEBUG_DAMAGE_NONE;
}

static bool scene_output_build_state(
    struct wlr_scene_output* scene_output, struct wlr_output_state* state,
    const struct wlr_scene_output_state_options* options
) {
  struct wlr_scene_output_state_options default_options = {0};
  if (!options) {
    options = &default_options;
  }
  // The state that showed the previous layer buffers was committed or dropped by now.
  scene_output_unlock_layer_buffers(scene_output);
  scene_output->capture_exclusion = WLR_SCENE_CAPTURE_EXCLUSION_NONE;
  struct wlr_scene_timer* timer = options->timer;
  struct timespec start_time;
  if (timer) {
    clock_gettime(CLOCK_MONOTONIC, &start_time);
    wlr_scene_timer_finish(timer);
    *timer = (struct wlr_scene_timer){0};
  }

  if ((state->committed & WLR_OUTPUT_STATE_ENABLED) && !state->enabled) {
    // if the state is being disabled, do nothing.
    return true;
  }

  struct wlr_scene* stale_scene = scene_output->scene;
  if (pixman_region32_not_empty(&stale_scene->blur_visibility_stale)) {
    pixman_region32_t stale;
    pixman_region32_init(&stale);
    pixman_region32_copy(&stale, &stale_scene->blur_visibility_stale);
    pixman_region32_clear(&stale_scene->blur_visibility_stale);
    scene_update_region(stale_scene, &stale);
    pixman_region32_fini(&stale);
  }
  struct optimized_blur_source* source;
  wl_list_for_each(source, &stale_scene->blur_sources, link) { optimized_blur_look_ahead(scene_output, source->blur); }

  struct wlr_output* output = scene_output->output;
  enum wlr_scene_debug_damage_option debug_damage = scene_output->scene->debug_damage_option;
  struct scene_effects* effects = scene_effects_get(scene_output->scene, false);
  const bool transient_effects = effects != NULL && effects->transient > 0;
  const bool persistent_effects = effects != NULL && effects->persistent > 0;
  const bool bounded_effects = effects != NULL && effects->bounded > 0;

  // A pending output description can switch between linear and encoded
  // composition. Repaint before reusing a swapchain buffer from the old path.
  if (state->committed & WLR_OUTPUT_STATE_IMAGE_DESCRIPTION) {
    scene_output_damage_whole(scene_output);
  }

  struct wlr_color_transform* gamma_lut = NULL;
  // The DRM gamma capability query takes modeset locks. Only query when a
  // shader gamma transform could actually be applied.
  if (scene_output->gamma_lut_color_transform != NULL
      && output->renderer->features.output_color_transform
      && wlr_output_get_gamma_size(output) == 0) {
    gamma_lut = scene_output->gamma_lut_color_transform;
  }
  const bool render_gamma_lut = gamma_lut != NULL;
  if (gamma_lut != scene_output->prev_gamma_lut_color_transform) {
    scene_output_damage_whole(scene_output);
  }

  if (scene_output_picture_stays(scene_output, state, options, effects)) {
    scene_output_take_damage(scene_output, state);
    wlr_output_state_set_buffer(state, scene_output->shown_picture);
    if (scene_output->in_timeline != NULL) {
      wlr_output_state_set_wait_timeline(state, scene_output->in_timeline, scene_output->shown_picture_point);
      scene_output->out_point++;
      wlr_output_state_set_signal_timeline(state, scene_output->out_timeline, scene_output->out_point);
    }
    if (timer) {
      struct timespec end_time, duration;
      clock_gettime(CLOCK_MONOTONIC, &end_time);
      timespec_sub(&duration, &end_time, &start_time);
      timer->pre_render_duration = timespec_to_nsec(&duration);
    }
    TRACY_MARK_FRAME;
    return true;
  }
  scene_output->built_picture = NULL;

  struct render_data render_data = {
      .transform = output->transform,
      .scale = output->scale,
      .logical = {.x = scene_output->x, .y = scene_output->y},
      .output = scene_output,
      .hdr = output_pending_image_description(output, state) != NULL
          && output_pending_image_description(output, state)->transfer_function
              == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
      .effects = effects,
      .transient_effects = transient_effects,
  };

  int resolution_width, resolution_height;
  output_pending_resolution(output, state, &resolution_width, &resolution_height);

  if (state->committed & WLR_OUTPUT_STATE_TRANSFORM) {
    if (render_data.transform != state->transform) {
      scene_output_damage_whole(scene_output);
    }

    render_data.transform = state->transform;
  }

  if (state->committed & WLR_OUTPUT_STATE_SCALE) {
    if (render_data.scale != state->scale) {
      scene_output_damage_whole(scene_output);
    }

    render_data.scale = state->scale;
  }

  render_data.trans_width = resolution_width;
  render_data.trans_height = resolution_height;
  wlr_output_transform_coords(render_data.transform, &render_data.trans_width, &render_data.trans_height);

  render_data.logical.width = render_data.trans_width / render_data.scale;
  render_data.logical.height = render_data.trans_height / render_data.scale;
  render_data.blur_data = blur_data_at_scale(&scene_output->scene->blur_data, render_data.scale);

  struct render_list_constructor_data list_con = {
      .box = render_data.logical,
      .render_list = &scene_output->render_list,
      // Blur can repaint pixels behind a clear-colored node. Keep that node
      // in the draw list so it covers the blurred backdrop again afterwards.
      .cull_background = scene_output->scene->calculate_visibility
          && !transient_effects
          && !is_scene_blur_enabled(&scene_output->scene->blur_data),
      .highlight_transparent_region = scene_output->scene->highlight_transparent_region,
      .fractional_scale = floor(render_data.scale) != render_data.scale,
      .background_color = scene_output->scene->background_color,
      .persistent_effects = persistent_effects || bounded_effects,
      .effect_expand = scene_effects_max_expand(effects),
  };
  // A leaf whose own box misses the output can still reach it with an expand margin; the iterator tests each leaf's
  // expanded visible region against the output box itself.
  struct wlr_box list_walk_box = list_con.box;
  list_walk_box.x -= list_con.effect_expand;
  list_walk_box.y -= list_con.effect_expand;
  list_walk_box.width += 2 * list_con.effect_expand;
  list_walk_box.height += 2 * list_con.effect_expand;

  {
    TRACY_ZONE_START_N("render list");
    list_con.render_list->size = 0;
    scene_nodes_in_box(&scene_output->scene->tree.node, &list_walk_box, construct_render_list_iterator, &list_con);
    array_realloc(list_con.render_list, list_con.render_list->size);
    TRACY_WHEN_CONNECTED(
        TRACY_ZONE_TEXT_f("%s %zu", output->name, list_con.render_list->size / sizeof(struct render_list_entry));
    )
    TRACY_ZONE_END;
  }

  struct render_list_entry* list_data = list_con.render_list->data;
  int list_len = list_con.render_list->size / sizeof(*list_data);
  render_data.entries = list_data;
  render_data.entry_count = list_len;
  scene_output_choose_blur_sources(scene_output, list_data, list_len, list_con.effect_expand > 0);

  bool hide_excluded = false;
  for (int i = 0; options->hide_capture_excluded && !hide_excluded && i < list_len; i++) {
    hide_excluded = wlr_scene_node_capture_excluded(list_data[i].node);
  }

  // Looked up only with scene effects, output slots, or a capture copy; otherwise
  // there is nothing to draw, save, or release.
  const bool capture_pending = options->effect_capture_pending;
  const bool capture_copy = capture_pending || hide_excluded;
  struct scene_output_effects* output_effects =
      effects != NULL || capture_copy || scene_output->output_effects_configured
      ? scene_output_effects_get(scene_output, false)
      : NULL;

  if (output_effects != NULL) {
    memcpy(render_data.audio, output_effects->audio, sizeof(render_data.audio));
  }

  // Only a visible in-place slot makes a pending capture differ from the display.
  bool in_place_visible = false;
  render_data.persistent_visible = false;
  if (persistent_effects) {
    for (int i = 0; i < list_len; i++) {
      struct scene_animation* animation = effect_over_node(list_data[i].node);
      if (animation == NULL || !animation->persistent) {
        continue;
      }
      render_data.persistent_visible = true;
      in_place_visible = animation->in_place;
      if (in_place_visible || !capture_pending) {
        break;
      }
    }
  }
  if (output_effects_active(output_effects)) {
    render_data.persistent_visible = true;
    in_place_visible = true;
  }
  if (bounded_effects && !render_data.transient_effects) {
    for (int i = 0; i < list_len; i++) {
      const struct scene_animation* animation = effect_over_node(list_data[i].node);
      if (animation != NULL && animation->bounded) {
        render_data.transient_effects = true;
        break;
      }
    }
  }
  if (!render_data.transient_effects && !render_data.persistent_visible) {
    fx_renderer_clear_animation_buffers(output);
  }

  bool strip_effects = capture_pending && in_place_visible && (output_effects == NULL || !output_effects->in_capture);
  bool unfiltered_pass = strip_effects || hide_excluded;
  if (unfiltered_pass && output_effects == NULL) {
    output_effects = scene_output_effects_get(scene_output, true);
    if (output_effects == NULL) {
      if (hide_excluded) {
        scene_output->capture_exclusion = WLR_SCENE_CAPTURE_EXCLUSION_FAILED;
      }
      unfiltered_pass = strip_effects = hide_excluded = false;
    }
  }
  if (output_effects != NULL) {
    if (output_effects->capture_was_pending && !capture_copy) {
      // The capture ended: its histories and buffers go with it.
      scene_reset_capture_histories(scene_output->scene, output);
      output_effects_release_capture(scene_output);
    }
    output_effects->capture_was_pending = capture_copy;
  }
  if (strip_effects) {
    // The display composition redraws everything the unfiltered one drew.
    scene_output_damage_whole(scene_output);
  }

  // A still copies the whole buffer: what an older frame left in it, a software cursor included, is drawn over first.
  if (debug_damage == WLR_SCENE_DEBUG_DAMAGE_RERENDER || transient_effects || options->still != NULL) {
    scene_output_damage_whole(scene_output);
  }

  struct timespec now;
  if (debug_damage == WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT) {
    struct wl_list* regions = &scene_output->damage_highlight_regions;
    clock_gettime(CLOCK_MONOTONIC, &now);

    // add the current frame's damage if there is damage
    if (!pixman_region32_empty(&scene_output->damage_ring.current)) {
      struct highlight_region* current_damage = calloc(1, sizeof(*current_damage));
      if (current_damage) {
        pixman_region32_init(&current_damage->region);
        pixman_region32_copy(&current_damage->region, &scene_output->damage_ring.current);
        current_damage->when = now;
        wl_list_insert(regions, &current_damage->link);
      }
    }

    pixman_region32_t acc_damage;
    pixman_region32_init(&acc_damage);
    struct highlight_region *damage, *tmp_damage;
    wl_list_for_each_safe(damage, tmp_damage, regions, link) {
      // remove overlapping damage regions
      pixman_region32_subtract(&damage->region, &damage->region, &acc_damage);
      pixman_region32_union(&acc_damage, &acc_damage, &damage->region);

      // if this damage is too old or has nothing in it, get rid of it
      struct timespec time_diff;
      timespec_sub(&time_diff, &now, &damage->when);
      if (timespec_to_msec(&time_diff) >= HIGHLIGHT_DAMAGE_FADEOUT_TIME || pixman_region32_empty(&damage->region)) {
        highlight_region_destroy(damage);
      }
    }

    scene_output_damage(scene_output, &acc_damage);
    pixman_region32_fini(&acc_damage);
  }

  expand_damage_to_effects(
      scene_output, effects, output_effects, &render_data, &scene_output->pending_commit_damage, true
  );
  scene_output_take_damage(scene_output, state);
  scene_output->scanout_damage_buffer = NULL;

  // We only want to try direct scanout if:
  // - There is only one entry in the render list
  // - There are no color transforms that need to be applied
  // - Damage highlight debugging is not enabled
  enum scene_direct_scanout_result scanout_result = SCANOUT_INELIGIBLE;
  enum wlr_scene_direct_scanout_status scanout_status;
  struct plane_frame planes;
  plane_frame_init(&planes);
  // A layer state fails while the output has no CRTC (wlroots DRM), as on the commit that enables it again.
  const bool layers_allowed = output->enabled && !(state->committed & (WLR_OUTPUT_STATE_ENABLED | WLR_OUTPUT_STATE_MODE));
  if (scene_output->overlay_layer != NULL && layers_allowed) {
    // A layer left out of a state keeps its last buffer: each state turns it off unless it shows it.
    scene_output->overlay_layer_states[0] = (struct wlr_output_layer_state){.layer = scene_output->overlay_video_layer};
    scene_output->overlay_layer_states[1] = (struct wlr_output_layer_state){.layer = scene_output->overlay_layer};
    scene_output_set_overlay_layers(scene_output, state);
  }
  // The policy comes first: an output with scanout turned off reports that, whatever else is on screen.
  if (!scene_output->scene->direct_scanout || !scene_output->direct_scanout_enabled || options->still != NULL) {
    scanout_status = WLR_SCENE_DIRECT_SCANOUT_DISABLED;
  } else if (options->color_transform != NULL) {
    scanout_status = WLR_SCENE_DIRECT_SCANOUT_COLOR;
  } else if (options->capture_sdr) {
    scanout_status = WLR_SCENE_DIRECT_SCANOUT_CAPTURE;
  } else if (
      render_gamma_lut
      || scene_output_hdr_white_point_active(scene_output, output_pending_image_description(output, state))
  ) {
    scanout_status = WLR_SCENE_DIRECT_SCANOUT_COLOR;
  } else if (list_len == 0) {
    scanout_status = WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE;
  } else if (scanout_list_len(list_data, list_len) > 1) {
    scanout_status = WLR_SCENE_DIRECT_SCANOUT_COMPOSITED;
    if (scene_output->overlay_backoff > 0) {
      // Keeps the refusal that started the wait: it is still the reason.
      scene_output->overlay_backoff--;
    } else if (!scene_output->overlay_planes_enabled) {
      scene_output->overlay_refusal = "overlay planes off";
    } else if (!layers_allowed) {
      scene_output->overlay_refusal = "output enabling or changing mode";
    } else if (debug_damage == WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT) {
      scene_output->overlay_refusal = "debug damage";
    } else if (options->swapchain != NULL || options->workspace_from != NULL) {
      scene_output->overlay_refusal = "offscreen pass";
    } else if (capture_pending) {
      scene_output->overlay_refusal = "capture";
    } else if (unfiltered_pass) {
      scene_output->overlay_refusal = "unfiltered pass";
    } else if (output_effects_active(output_effects)) {
      scene_output->overlay_refusal = "output effects";
    } else {
      const int len = scanout_list_len(list_data, list_len);
      render_data.animation_render_locks = options->animation_render_locks;
      if (scene_output_try_planes(scene_output, state, &render_data, list_data, len, &planes)) {
        scanout_status = WLR_SCENE_DIRECT_SCANOUT_OVERLAY;
        scanout_result = SCANOUT_CANDIDATE;
        render_data.planes = &planes;
      }
    }
    if (render_data.planes == NULL) {
      plane_frame_finish(&planes);
      plane_frame_init(&planes);
      log_composited_entries(scene_output->scene, list_data, list_len, scene_output->overlay_refusal);
    }
  } else if (debug_damage == WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT) {
    scanout_status = WLR_SCENE_DIRECT_SCANOUT_DEBUG_DAMAGE;
  } else if (hide_excluded) {
    scanout_status = WLR_SCENE_DIRECT_SCANOUT_CAPTURE;
  } else {
    scanout_result = scene_entry_try_direct_scanout(&list_data[0], state, &render_data, NULL, 0, NULL, &scanout_status);
  }
  scene_output->direct_scanout_status = scanout_status;
  scene_output->direct_scanout_buffer = scanout_result == SCANOUT_SUCCESS
      ? wlr_scene_buffer_from_node(list_data[0].node)
      : render_data.planes != NULL ? wlr_scene_buffer_from_node(planes.primary->node)
                                   : NULL;

  if (scanout_result == SCANOUT_INELIGIBLE) {
    if (scene_output->dmabuf_feedback_debounce > 0) {
      // We cannot scan out, so count down towards sending composition dmabuf feedback
      scene_output->dmabuf_feedback_debounce--;
    }
  } else if (scene_output->dmabuf_feedback_debounce < DMABUF_FEEDBACK_DEBOUNCE_FRAMES) {
    // We either want to scan out or successfully scanned out, so count up towards sending
    // scanout dmabuf feedback
    scene_output->dmabuf_feedback_debounce++;
  }

  bool scanout = scanout_result == SCANOUT_SUCCESS;
  if (scene_output->prev_scanout != scanout) {
    scene_output->prev_scanout = scanout;
    wlr_log(WLR_DEBUG, "Direct scan-out %s", scanout ? "enabled" : "disabled");
  }

  if (scanout || (render_data.planes != NULL && scene_output->plane_picture_reused)) {
    if (wlr_renderer_is_fx(output->renderer)) {
      // The shared blend target did not receive the scanned-out frame.
      fx_offscreen_buffers_invalidate_blend(output);
    }
    if (scanout) {
      scene_output_note_planes(scene_output, NULL);
      scene_output_set_picture(scene_output, NULL);
    }
    scene_output_state_attempt_gamma(scene_output, state);

    if (timer) {
      struct timespec end_time, duration;
      clock_gettime(CLOCK_MONOTONIC, &end_time);
      timespec_sub(&duration, &end_time, &start_time);
      timer->pre_render_duration = timespec_to_nsec(&duration);
    }

    plane_frame_finish(&planes);
    TRACY_MARK_FRAME;
    return true;
  }

  struct wlr_buffer* buffer = NULL;
  if (render_data.planes != NULL) {
    // The plane above blends by the picture's alpha, which only the view of its buffer declares.
    buffer = wlr_buffer_lock(
        planes.layout == WLR_SCENE_PLANE_UNDER ? scene_output->overlay_layer_states[1].buffer : planes.picture
    );
  } else if (options->buffer != NULL) {
    buffer = wlr_buffer_lock(options->buffer);
  } else {
    struct wlr_swapchain* swapchain = options->swapchain;
    if (!swapchain) {
      if (!wlr_output_configure_primary_swapchain(output, state, &output->swapchain)) {
        plane_frame_finish(&planes);
        TRACY_MARK_FRAME;
        return false;
      }

      swapchain = output->swapchain;
    }

    buffer = wlr_swapchain_acquire(swapchain);
  }
  if (buffer == NULL) {
    plane_frame_finish(&planes);
    TRACY_MARK_FRAME;
    return false;
  }

  assert(buffer->width == resolution_width && buffer->height == resolution_height);
  if (wlr_renderer_is_fx(output->renderer)) {
    fx_renderer_set_allocator(output->renderer, output->allocator);
  }

  if (timer) {
    timer->render_timer = wlr_render_timer_create(output->renderer);

    struct timespec end_time, duration;
    clock_gettime(CLOCK_MONOTONIC, &end_time);
    timespec_sub(&duration, &end_time, &start_time);
    timer->pre_render_duration = timespec_to_nsec(&duration);
  }

  if (gamma_lut != scene_output->prev_gamma_lut_color_transform
      || scene_output->prev_supplied_color_transform != options->color_transform
      || scene_output->color_transform_dirty
      || (state->committed & WLR_OUTPUT_STATE_IMAGE_DESCRIPTION)) {
    const struct wlr_output_image_description* output_description = output_pending_image_description(output, state);
    if (!scene_output_combine_color_transforms(scene_output, options->color_transform, output_description, gamma_lut)) {
      wlr_buffer_unlock(buffer);
      plane_frame_finish(&planes);
      return false;
    }
  }

  scene_output->in_point++;
  const struct wlr_buffer_pass_options pass_options = {
      .timer = timer ? timer->render_timer : NULL,
      .color_transform = scene_output->combined_color_transform,
      .signal_timeline = scene_output->in_timeline,
      .signal_point = scene_output->in_point,
  };
  struct wlr_render_pass* render_pass = wlr_renderer_is_fx(output->renderer)
      ? fx_renderer_begin_output_buffer_pass(output, buffer, &pass_options)
      : wlr_renderer_begin_buffer_pass(output->renderer, buffer, &pass_options);
  if (render_pass == NULL) {
    wlr_buffer_unlock(buffer);
    plane_frame_finish(&planes);

    TRACY_MARK_FRAME;
    return false;
  }

  render_data.render_pass = render_pass;

  pixman_region32_init(&render_data.damage);
  pixman_region32_t backdrop;
  pixman_region32_init(&backdrop);
  scene_output_note_planes(scene_output, render_data.planes);
  struct wlr_buffer* aged_buffer = render_data.planes != NULL ? planes.picture : buffer;
  wlr_damage_ring_rotate_buffer(&scene_output->damage_ring, aged_buffer, &render_data.damage);
  wlr_damage_ring_rotate_buffer(&scene_output->backdrop_damage_ring, aged_buffer, &backdrop);
  scene_output_set_picture(scene_output, planes.picture);
  scene_output->plane_picture_point = scene_output->in_point;
  // What the effects and a full redraw add below counts as backdrop.
  pixman_region32_t recorded;
  pixman_region32_init(&recorded);
  pixman_region32_copy(&recorded, &render_data.damage);
  if (format_view_begin_draw(buffer)) {
    // A composite drew this buffer without alpha, which the display reads now: beside the window the picture would show
    // only what is drawn from here on.
    pixman_region32_union_rect(&render_data.damage, &render_data.damage, 0, 0, buffer->width, buffer->height);
  }
  expand_damage_to_effects(scene_output, effects, output_effects, &render_data, &render_data.damage, false);

  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(render_pass);
  fx_pass->require_animation_success = options->require_animation_success || options->workspace_from != NULL;
  if (fx_pass->require_animation_success) {
    // Discard errors predating this composition; only this frame may reject it.
    while (glGetError() != GL_NO_ERROR) {
    }
  }
  if (fx_pass->needs_full_damage) {
    pixman_region32_t full_damage;
    pixman_region32_init_rect(&full_damage, 0, 0, buffer->width, buffer->height);
    pixman_region32_union(&render_data.damage, &render_data.damage, &full_damage);
    wlr_output_state_set_damage(state, &full_damage);
    pixman_region32_fini(&full_damage);
  }
  bool drawn_for_capture_only = false;
  if (hide_excluded) {
    drawn_for_capture_only = pixman_region32_empty(&render_data.damage)
        && pixman_region32_empty(&state->damage)
        && !render_data.persistent_visible
        && !render_data.transient_effects;
    damage_capture_excluded(options, fx_pass, &render_data);
  }
  pixman_region32_subtract(&recorded, &render_data.damage, &recorded);
  pixman_region32_union(&backdrop, &backdrop, &recorded);
  pixman_region32_fini(&recorded);
  fx_pass->output_buffer->capture_sdr = options->capture_sdr && fx_pass->color_transform != NULL;
  bool should_compensate_blur = false;
  if (pixman_region32_not_empty(&render_data.damage)) {
    // Blur artifact prevention
    // Note: Supports individual blur node blur_data
    // Only compensate for blur artifacts when the damage doesn't span
    // the whole output
    const pixman_box32_t output_box = {
        .x1 = 0,
        .y1 = 0,
        .x2 = buffer->width,
        .y2 = buffer->height,
    };
    const bool full_damage = pixman_region32_contains_rectangle(&render_data.damage, &output_box) == PIXMAN_REGION_IN;

    // The extra region we copy and paste onto the framebuffer after render
    // for artifact removal
    pixman_region32_t blur_padding_region;
    pixman_region32_init(&blur_padding_region);

    // Bottom to top, check if the damage so far expanded by the to-be-rendered blur
    // nodes sampling size intersects with said nodes visible region. The
    // intersection gets expanded once more which becomes the region to be
    // copied before render and pasted onto the framebuffer after render
    // (the region where artifacts will be visible). This method fixes blur
    // nodes not updating properly when nearby, non-blurred nodes get
    // damaged while avoiding to re-render the whole nodes blur region. It
    // also allows for node-individual blur_data if needed in the future.
    for (int i = list_len - 1; i >= 0; i--) {
      struct render_list_entry* entry = &list_data[i];
      struct wlr_scene_node* node = entry->node;
      struct blur_data blur_data = render_data.blur_data;
      struct blur_reads reads;
      if (!should_blur_node_extend_damage(node, fx_pass, &blur_data, &render_data, &reads)) {
        continue;
      }

      // End early. No need to compensate for blur if the whole output
      // is damaged anyway, but still make sure to let the renderer know that
      // there's blur nodes to render.
      if (full_damage) {
        should_compensate_blur = false;
        fx_pass->has_blur = true;
        if (pixman_region32_empty(&scene_output->pending_backdrop_damage)) {
          break;
        }
      }

      if (apply_blur_region(entry, &reads, full_damage, &render_data, state, &backdrop, &blur_padding_region)) {
        should_compensate_blur = true;
        fx_pass->has_blur = true;
      }
    }

    // Expand the damage to compensate for blur
    if (should_compensate_blur) {
      // Compute the padding pixels around the blur where artifacts will be drawn
      pixman_region32_subtract(&fx_pass->blur_padding_region, &blur_padding_region, &render_data.damage);
      // Make sure that the padding and damage doesn't exceed the output bounds
      pixman_region32_intersect_rect(
          &fx_pass->blur_padding_region, &fx_pass->blur_padding_region, 0, 0, output->width, output->height
      );

      // Combine with the render damage (we need to redraw the padding area as well)
      pixman_region32_union(&render_data.damage, &render_data.damage, &fx_pass->blur_padding_region);
      pixman_region32_intersect_rect(&render_data.damage, &render_data.damage, 0, 0, output->width, output->height);
    }

    pixman_region32_fini(&blur_padding_region);
  }
  pixman_region32_fini(&backdrop);

  if (fx_pass->has_blur || render_data.transient_effects || render_data.persistent_visible) {
    TRACY_ZONE_START_N("fx_render_pass_init_offscreen_buffers");
    TRACY_ZONE_TEXT(output->name, strlen(output->name));
    const bool initialized = fx_render_pass_init_offscreen_buffers(render_pass, output);
    TRACY_ZONE_END;
    if (initialized) {
      fx_offscreen_buffers_set_damage_cb(fx_pass->fx_offscreen_buffers, scene_output_program_damage, scene_output);
    } else {
      fx_pass->animation_failed = true;
      fx_pass->has_blur = false;
      should_compensate_blur = false;
      drawn_for_capture_only = false;
      // This frame draws blur nodes without blur: the next one must redraw them.
      wlr_damage_ring_add_whole(&scene_output->damage_ring);
      wlr_damage_ring_add_whole(&scene_output->backdrop_damage_ring);
    }
  }
  // Under the picture, the damage is that of the window's buffer.
  const bool under_picture = render_data.planes != NULL && planes.layout == WLR_SCENE_PLANE_UNDER;
  if (drawn_for_capture_only) {
    // The screen's pixels stay as they are: a capture that waits for a change goes on waiting.
    pixman_region32_clear(&state->damage);
  } else if (!under_picture && (state->committed & WLR_OUTPUT_STATE_DAMAGE)) {
    // The clips cover every pixel this frame draws: a redraw kept for buffer age may differ from what is on screen
    // (blur dropped above, time-based effects), and PSR2 selective update shows only the clipped rows.
    pixman_region32_union(&state->damage, &state->damage, &render_data.damage);
  }
  struct fx_framebuffer* blur_saved_pixels = NULL;
  if (should_compensate_blur) {
    // Capture the padding pixels around the blur where artifacts will be drawn
    // and draw them back after rendering the scene.
    blur_saved_pixels = fx_render_pass_blur_saved_pixels_buffer(fx_pass);
    if (blur_saved_pixels != NULL) {
      fx_render_pass_read_to_buffer(fx_pass, &fx_pass->blur_padding_region, blur_saved_pixels, fx_pass->buffer);
    }
  }

  const struct wlr_scene_buffer* top = list_len > 0 && list_data[0].node->type == WLR_SCENE_NODE_BUFFER
      ? wlr_scene_buffer_from_node(list_data[0].node)
      : NULL;
  prepare_corner_tiles(
      &render_data,
      render_data.planes == NULL && !unfiltered_pass && options->still == NULL && options->workspace_from == NULL
          && !render_data.transient_effects && !render_data.persistent_visible && !fx_pass->has_color_transform
          && !fx_pass->animation_failed
          && (top == NULL || top->opacity >= 1.0f)
  );

  pixman_region32_t background;
  pixman_region32_init(&background);
  pixman_region32_copy(&background, &render_data.damage);
  if (render_data.corners_kept) {
    pixman_region32_subtract(&background, &background, &scene_output->corners.region);
  }

  // Cull areas of the background that are occluded by opaque regions of
  // scene nodes above. Those scene nodes will just render atop having us
  // never see the background.
  if (scene_output->scene->calculate_visibility) {
    for (int i = list_len - 1; i >= 0; i--) {
      struct render_list_entry* entry = &list_data[i];

      // We must only cull opaque regions that are visible by the node.
      // The node's visibility will have the knowledge of a black rect
      // that may have been omitted from the render list via the black
      // rect optimization. In order to ensure we don't cull background
      // rendering in that black rect region, consider the node's visibility.
      pixman_region32_t opaque;
      pixman_region32_init(&opaque);
      scene_node_opaque_region(effects, entry->node, entry->x, entry->y, &opaque);
      pixman_region32_intersect(&opaque, &opaque, &entry->node->visible);
      pixman_region32_translate(&opaque, -scene_output->x, -scene_output->y);
      logical_to_buffer_coords(&opaque, &render_data, false);
      pixman_region32_subtract(&background, &background, &opaque);
      pixman_region32_fini(&opaque);
    }

    if (floor(render_data.scale) != render_data.scale) {
      wlr_region_expand(&background, &background, 1);

      // reintersect with the damage because we never want to render
      // outside of the damage region
      pixman_region32_intersect(&background, &background, &render_data.damage);
    }
  }

  if (render_data.planes != NULL) {
    // The window shows through a clear part of the picture above it. It covers a black part of the one below it, since
    // a client may leave translucent texels in what it declares opaque.
    pixman_region32_t shown;
    pixman_region32_init(&shown);
    pixman_region32_subtract(&shown, &render_data.damage, &planes.clip);
    pixman_region32_subtract(&background, &background, &shown);
    if (pixman_region32_not_empty(&shown)) {
      wlr_render_pass_add_rect(
          render_pass,
          &(struct wlr_render_rect_options){
              .box = {.width = buffer->width, .height = buffer->height},
              .color = {.a = under_picture ? 0.0f : 1.0f},
              .clip = &shown,
              .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
          }
      );
    }
    pixman_region32_fini(&shown);
  }

  // Replace damaged pixels, including alpha, rather than blending with the
  // previous frame retained in this swapchain buffer.
  render_background(render_pass, scene_output->scene, buffer, &background, WLR_RENDER_BLEND_MODE_NONE);
  pixman_region32_fini(&background);

  // A usable cache stays usable through this frame: the cache entry re-renders it whole or keeps it.
  pixman_region32_init(&render_data.faded);
  for (int i = 0; i < list_len && fx_render_pass_optimized_blur_reusable(fx_pass); i++) {
    struct wlr_scene_node* node = list_data[i].node;
    if (node->type != WLR_SCENE_NODE_BLUR || !blur_draws_opaque(wlr_scene_blur_from_node(node))) {
      continue;
    }
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    pixman_region32_copy(&render_data.faded, &node->visible);
    if (!fx_corner_radii_is_empty(&blur->corners)) {
      pixman_region32_t corners =
          create_corner_location_region(blur->corners, list_data[i].x, list_data[i].y, blur->width, blur->height);
      pixman_region32_subtract(&render_data.faded, &render_data.faded, &corners);
      pixman_region32_fini(&corners);
    }
    pixman_region32_translate(&render_data.faded, -scene_output->x, -scene_output->y);
    logical_to_buffer_coords(&render_data.faded, &render_data, false);
    render_data.faded_entry = &list_data[i];
    break;
  }

  // The unfiltered composition, when it runs, emits output_sample; a display
  // composition drawn after it does not.
  bool cursors_drawn = false;
  if (unfiltered_pass) {
    struct render_data clean = render_data;
    clean.effect_capture = true;
    clean.capture_keeps_effects = !strip_effects;
    clean.hide_excluded = hide_excluded;
    render_workspace_scene(options, &clean);
    // A still is a capture too, without the pointer and the output's effects.
    if (options->still != NULL && hide_excluded) {
      *options->still_written = fx_render_pass_copy_out(fx_pass, options->still);
    }
    if (clean.capture_keeps_effects) {
      render_output_effects(output_effects, &clean);
    }
    wlr_output_add_software_cursors_to_render_pass(output, render_pass, &render_data.damage);
    // The copy takes the whole buffer: the blur padding goes back first.
    if (blur_saved_pixels != NULL) {
      fx_render_pass_read_to_buffer(fx_pass, &fx_pass->blur_padding_region, fx_pass->buffer, blur_saved_pixels);
    }
    const bool saved = fx_render_pass_save_effect_capture(fx_pass);
    if (saved) {
      fx_pass->output_buffer->effect_capture_owner = scene_output;
    }
    if (hide_excluded) {
      scene_output->capture_exclusion =
          saved ? WLR_SCENE_CAPTURE_EXCLUSION_HIDDEN : WLR_SCENE_CAPTURE_EXCLUSION_FAILED;
    }
    // Excluded nodes stay on screen even without the copy.
    if (saved || hide_excluded) {
      // Start the display composition from the background again.
      render_background(render_pass, scene_output->scene, buffer, &render_data.damage, WLR_RENDER_BLEND_MODE_NONE);
      render_data.sampled_earlier = true;
      render_workspace_scene(options, &render_data);
    } else {
      // Without its capture the frame is shown unfiltered.
      cursors_drawn = true;
    }
  } else {
    render_workspace_scene(options, &render_data);
  }
  for (int i = list_len - 1; i >= 0; i--) {
    struct render_list_entry* entry = &list_data[i];

    if (entry->node->type == WLR_SCENE_NODE_BUFFER) {
      struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(entry->node);
      if (buffer->plane_feedback && get_current_time_msec() - buffer->motion_ms[0] > PLANE_REFUSAL_MS) {
        buffer->plane_feedback = false;
      }

      // Direct scanout counts up to DMABUF_FEEDBACK_DEBOUNCE_FRAMES before sending new dmabuf
      // feedback, and on composition we wait until it hits zero again. If we knew that an
      // entry could never be a scanout candidate, we could send feedback to it
      // unconditionally without debounce, but for now it is all or nothing
      if (scene_output->dmabuf_feedback_debounce == 0
          && buffer->primary_output == scene_output
          && !buffer->plane_feedback) {
        struct wlr_linux_dmabuf_feedback_v1_init_options options = {
            .main_renderer = output->renderer,
            .scanout_primary_output = NULL,
        };

        scene_buffer_send_dmabuf_feedback(scene_output->scene, buffer, &options);
      }
    }
  }

  // With excluded nodes in view the still comes from the composition without them, or not at all.
  if (options->still != NULL && !cursors_drawn
      && scene_output->capture_exclusion == WLR_SCENE_CAPTURE_EXCLUSION_NONE) {
    *options->still_written = fx_render_pass_copy_out(fx_pass, options->still);
  }

  // A frame left unfiltered for a failed capture save shows no output effects either.
  if (!cursors_drawn) {
    render_output_effects(output_effects, &render_data);
  }

  if (debug_damage == WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT) {
    struct highlight_region* damage;
    wl_list_for_each(damage, &scene_output->damage_highlight_regions, link) {
      struct timespec time_diff;
      timespec_sub(&time_diff, &now, &damage->when);
      int64_t time_diff_ms = timespec_to_msec(&time_diff);
      float alpha = 1.0 - (double)time_diff_ms / HIGHLIGHT_DAMAGE_FADEOUT_TIME;

      wlr_render_pass_add_rect(
          render_pass,
          &(struct wlr_render_rect_options){
              .box = {.width = buffer->width, .height = buffer->height},
              .color = {.r = alpha * 0.5, .g = 0, .b = 0, .a = alpha * 0.5},
              .clip = &damage->region,
          }
      );
    }
  }

  if (!cursors_drawn) {
    wlr_output_add_software_cursors_to_render_pass(output, render_pass, &render_data.damage);
  }

  if (blur_saved_pixels != NULL) {
    // Render the saved pixels over the blur artifacts
    fx_render_pass_read_to_buffer(fx_pass, &fx_pass->blur_padding_region, fx_pass->buffer, blur_saved_pixels);
  }

  pixman_region32_fini(&render_data.faded);
  pixman_region32_fini(&render_data.damage);
  plane_frame_finish(&planes);

  // The one in-fence of a commit with planes must cover the window's wait point too. in_point materializes only when
  // the render thread runs this submit, after the frame is built, so the pass waits for that point on the GPU.
  const struct wlr_scene_buffer* video =
      planes.window != planes.primary ? wlr_scene_buffer_from_node(planes.window->node) : NULL;
  const bool window_waited = render_data.planes == NULL
      || ((state->wait_timeline == NULL
           || fx_render_pass_wait_timeline(fx_pass, state->wait_timeline, state->wait_point))
          && (video == NULL
              || video->wait_timeline == NULL
              || fx_render_pass_wait_timeline(fx_pass, video->wait_timeline, video->wait_point)));
  if (!wlr_render_pass_submit(render_pass) || !window_waited) {
    wlr_buffer_unlock(buffer);

    // if we failed to render the buffer, it will have undefined contents
    wlr_scene_output_discard_frame(scene_output, true);

    TRACY_MARK_FRAME;
    return false;
  }

  if (render_data.planes != NULL) {
    // The state already shows the picture and the window. The blend target lacks the window.
    wlr_buffer_unlock(buffer);
    // Layers get no in-fence: the primary plane's fence holds the whole atomic commit, so it waits for both.
    if (scene_output->in_timeline != NULL) {
      wlr_output_state_set_wait_timeline(state, scene_output->in_timeline, scene_output->in_point);
    }
    fx_offscreen_buffers_invalidate_blend(output);
    scene_output_state_attempt_gamma(scene_output, state);
    TRACY_MARK_FRAME;
    return true;
  }

  wlr_output_state_set_buffer(state, buffer);
  wlr_buffer_unlock(buffer);
  if (options->buffer == NULL && options->swapchain == NULL) {
    scene_output->built_picture = buffer;
    scene_output->built_picture_point = scene_output->in_point;
  }

  if (scene_output->in_timeline != NULL) {
    wlr_output_state_set_wait_timeline(state, scene_output->in_timeline, scene_output->in_point);
    scene_output->out_point++;
    wlr_output_state_set_signal_timeline(state, scene_output->out_timeline, scene_output->out_point);
  }

  if (!render_gamma_lut) {
    scene_output_state_attempt_gamma(scene_output, state);
  }

  TRACY_MARK_FRAME;
  return true;
}

bool wlr_scene_output_build_state(
    struct wlr_scene_output* scene_output, struct wlr_output_state* state,
    const struct wlr_scene_output_state_options* options
) {
  struct wlr_output* output = scene_output->output;
  const bool enabled = state->committed & WLR_OUTPUT_STATE_ENABLED ? state->enabled : output->enabled;
  // Lock before collecting cursors for a pending HDR frame, then restore the
  // live output's policy until commit. Unlocking does not immediately restore
  // a hardware plane, so the pending frame keeps its composited cursor.
  scene_output_update_hdr_white_point_cursor(scene_output, output_pending_image_description(output, state), enabled);
  const bool success = scene_output_build_state(scene_output, state, options);
  scene_output_update_hdr_white_point_cursor(scene_output, output->image_description, output->enabled);
  return success;
}

int64_t wlr_scene_timer_get_duration_ns(struct wlr_scene_timer* timer) {
  int64_t pre_render = timer->pre_render_duration;
  if (!timer->render_timer) {
    return pre_render;
  }
  int64_t render = wlr_render_timer_get_duration_ns(timer->render_timer);
  return render != -1 ? pre_render + render : -1;
}

void wlr_scene_timer_finish(struct wlr_scene_timer* timer) {
  if (timer->render_timer) {
    wlr_render_timer_destroy(timer->render_timer);
  }
}

static void
scene_node_send_frame_done(struct wlr_scene_node* node, struct wlr_scene_output* scene_output, struct timespec* now) {
  if (!node->enabled) {
    return;
  }

  if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);
    struct wlr_scene_frame_done_event event = {
        .output = scene_output,
        .when = *now,
    };
    wlr_scene_buffer_send_frame_done(scene_buffer, &event);
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) { scene_node_send_frame_done(child, scene_output, now); }
  }
}

void wlr_scene_output_send_frame_done(struct wlr_scene_output* scene_output, struct timespec* now) {
  scene_node_send_frame_done(&scene_output->scene->tree.node, scene_output, now);
}

static void scene_output_for_each_scene_buffer(
    const struct wlr_box* output_box, struct wlr_scene_node* node, int lx, int ly,
    wlr_scene_buffer_iterator_func_t user_iterator, void* user_data
) {
  if (!node->enabled) {
    return;
  }

  lx += node->x;
  ly += node->y;

  if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_box node_box = {.x = lx, .y = ly};
    scene_node_get_size(node, &node_box.width, &node_box.height);

    struct wlr_box intersection;
    if (wlr_box_intersection(&intersection, output_box, &node_box)) {
      struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);
      user_iterator(scene_buffer, lx, ly, user_data);
    }
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) {
      scene_output_for_each_scene_buffer(output_box, child, lx, ly, user_iterator, user_data);
    }
  }
}

void wlr_scene_output_for_each_buffer(
    struct wlr_scene_output* scene_output, wlr_scene_buffer_iterator_func_t iterator, void* user_data
) {
  struct wlr_box box = {.x = scene_output->x, .y = scene_output->y};
  wlr_output_effective_resolution(scene_output->output, &box.width, &box.height);
  scene_output_for_each_scene_buffer(&box, &scene_output->scene->tree.node, 0, 0, iterator, user_data);
}
