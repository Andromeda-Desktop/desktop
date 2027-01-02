/*
 * This an unstable interface of wlroots. No guarantees are made regarding the
 * future consistency of this API.
 */
#ifndef WLR_USE_UNSTABLE
#error "Add -DWLR_USE_UNSTABLE to enable unstable wlroots features"
#endif

#ifndef WLR_TYPES_WLR_SCENE_H
#define WLR_TYPES_WLR_SCENE_H

/**
 * The scene-graph API provides a declarative way to display surfaces. The
 * compositor creates a scene, adds surfaces, then renders the scene on
 * outputs.
 *
 * The scene-graph API only supports basic 2D composition operations (like the
 * KMS API or the Wayland protocol does). For anything more complicated,
 * compositors need to implement custom rendering logic.
 */

#include "andromedafx/render/backdrop_probe.h"
#include "andromedafx/types/fx/blur_data.h"
#include "andromedafx/types/fx/clipped_region.h"
#include "andromedafx/types/fx/glass.h"
#include "andromedafx/types/linked_node.h"

#include <pixman.h>
#include <time.h>
#include <wayland-server-core.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/types/wlr_output_layer.h>
#include <wlr/util/addon.h>
#include <wlr/util/box.h>

struct wlr_output;
struct wlr_output_layout;
struct wlr_output_layout_output;
struct wlr_xdg_surface;
struct wlr_layer_surface_v1;
struct wlr_drag_icon;
struct wlr_surface;

struct wlr_scene_node;
struct wlr_scene_buffer;
struct wlr_scene_output_layout;

struct wlr_presentation;
struct wlr_linux_dmabuf_v1;
struct wlr_gamma_control_manager_v1;
struct wlr_color_manager_v1;
struct wlr_output_state;

typedef bool (*wlr_scene_buffer_point_accepts_input_func_t)(struct wlr_scene_buffer* buffer, double* sx, double* sy);

typedef void (*wlr_scene_buffer_iterator_func_t)(struct wlr_scene_buffer* buffer, int sx, int sy, void* user_data);

enum wlr_scene_node_type {
  // Keep wlroots node values stable because its separately compiled scene
  // helpers inspect nodes created by SceneFX.
  WLR_SCENE_NODE_TREE = 0,
  WLR_SCENE_NODE_RECT = 1,
  WLR_SCENE_NODE_BUFFER = 2,
  WLR_SCENE_NODE_BORDER,
  WLR_SCENE_NODE_SHADOW,
  WLR_SCENE_NODE_OPTIMIZED_BLUR,
  WLR_SCENE_NODE_BLUR,
};

/** A node is an object in the scene. */
struct wlr_scene_node {
  enum wlr_scene_node_type type;
  struct wlr_scene_tree* parent;

  struct wl_list link; // wlr_scene_tree.children

  bool enabled;
  // Set while the node has that clip addon; both lie in padding, so wlroots' layout is kept.
  bool tree_clipped;
  bool region_clipped;
  int x, y; // relative to parent

  struct {
    struct wl_signal destroy;
  } events;

  void* data;

  struct wlr_addon_set addons;

  struct {
    pixman_region32_t visible;
  } WLR_PRIVATE;
};

enum wlr_scene_debug_damage_option {
  WLR_SCENE_DEBUG_DAMAGE_NONE,
  WLR_SCENE_DEBUG_DAMAGE_RERENDER,
  WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT
};

/** What a built frame holds for captures of nodes excluded from them. */
enum wlr_scene_capture_exclusion {
  // No excluded node in the frame, or the build did not ask to hide any.
  WLR_SCENE_CAPTURE_EXCLUSION_NONE,
  // Imports of the frame's buffer read a copy without the excluded nodes.
  WLR_SCENE_CAPTURE_EXCLUSION_HIDDEN,
  // The frame shows excluded nodes and has no copy without them: captures must not read it.
  WLR_SCENE_CAPTURE_EXCLUSION_FAILED,
};

/** Where a window that keeps changing goes while the rest of the desktop stays one picture in the output's buffer. */
enum wlr_scene_plane_layout {
  /** No window has a plane: the output's buffer holds everything. */
  WLR_SCENE_PLANE_NONE,
  /** An opaque window on the primary plane, under the picture, which is clear where the window shows. */
  WLR_SCENE_PLANE_UNDER,
  /** The topmost window, which may be translucent, over the picture without it on the primary plane. */
  WLR_SCENE_PLANE_OVER,
};

/** What decides whether the display takes a plane layout; a window's place on the output does not. */
struct wlr_scene_plane_test {
  enum wlr_scene_plane_layout layout;
  // Identity only: the window, and the client buffer on the video layer.
  const void* window;
  const void* video;
  struct wlr_box dst;
  struct wlr_fbox src;
  uint32_t format, video_format, picture_format;
  uint64_t modifier, video_modifier, picture_modifier;
  // The cursor's size on its plane, 0 without one, and the pixels per second of every screen: they share the bandwidth.
  int cursor_width, cursor_height;
  uint64_t scanned;
};

/** Whether a frame scanned a client buffer out directly, and if not, the first reason it could not. */
enum wlr_scene_direct_scanout_status {
  WLR_SCENE_DIRECT_SCANOUT_ACTIVE,
  // Turned off for the output, or for the scene through WLR_SCENE_DISABLE_DIRECT_SCANOUT.
  WLR_SCENE_DIRECT_SCANOUT_DISABLED,
  // Nothing on the output, or the one visible node is not a client buffer.
  WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE,
  // More than one node is visible on the output.
  WLR_SCENE_DIRECT_SCANOUT_COMPOSITED,
  WLR_SCENE_DIRECT_SCANOUT_EFFECTS,
  // A color transform, gamma LUT, HDR white point, or buffer color description needs conversion.
  WLR_SCENE_DIRECT_SCANOUT_COLOR,
  // An HDR output is being captured as SDR.
  WLR_SCENE_DIRECT_SCANOUT_CAPTURE,
  // An ancestor clip crops the buffer.
  WLR_SCENE_DIRECT_SCANOUT_CROPPED,
  WLR_SCENE_DIRECT_SCANOUT_TRANSFORM,
  // The frame also changes the mode, enabled state, or render format.
  WLR_SCENE_DIRECT_SCANOUT_MODESET,
  // Something holds the output's render lock, such as a capture or an animation.
  WLR_SCENE_DIRECT_SCANOUT_RENDER_LOCKED,
  WLR_SCENE_DIRECT_SCANOUT_SOFTWARE_CURSOR,
  // The backend test rejected the buffer, for instance its format or modifier.
  WLR_SCENE_DIRECT_SCANOUT_REJECTED,
  WLR_SCENE_DIRECT_SCANOUT_DEBUG_DAMAGE,
  // The buffer is on the primary plane and the nodes above it are composited into one overlay plane.
  WLR_SCENE_DIRECT_SCANOUT_OVERLAY,
};

/**
 * A sub-tree in the scene-graph.
 *
 * Do not add members here. struct wlr_scene embeds this struct by value, so its
 * size decides the offset of every following wlr_scene member. Compositors link
 * scene helpers from wlroots proper (wlr_scene_subsurface_tree_create,
 * wlr_scene_xdg_surface_create), and those were compiled against wlroots' own
 * definition. Growing this struct silently repoints their reads of
 * wlr_scene.outputs and friends. Per-tree state goes in a wlr_addon on
 * wlr_scene_tree.node instead, as wlr_scene_tree_set_clip does.
 */
struct wlr_scene_tree {
  struct wlr_scene_node node;

  struct wl_list children; // wlr_scene_node.link
};

/** The root scene-graph node. */
struct wlr_scene {
  struct wlr_scene_tree tree;

  struct wl_list outputs; // wlr_scene_output.link

  // May be NULL
  struct wlr_linux_dmabuf_v1* linux_dmabuf_v1;
  struct wlr_gamma_control_manager_v1* gamma_control_manager_v1;
  struct wlr_color_manager_v1* color_manager_v1;

  bool restack_xwayland_surfaces;

  struct {
    struct wl_listener linux_dmabuf_v1_destroy;
    struct wl_listener gamma_control_manager_v1_destroy;
    struct wl_listener gamma_control_manager_v1_set_gamma;
    struct wl_listener color_manager_v1_destroy;

    enum wlr_scene_debug_damage_option debug_damage_option;
    bool direct_scanout;
    bool calculate_visibility;
    bool highlight_transparent_region;

    struct blur_data blur_data;
    // Bumped on every node update, also one that only brings new content; keys the optimized blur's consumer cache.
    uint64_t update_serial;
    // Bumped when what lies at a point may have changed; new content alone leaves it (wlr_scene_hit_serial).
    uint64_t hit_serial;
    // The render list whose blur sources stand: the output, hit_serial and length they were chosen for.
    struct {
      const struct wlr_scene_output* output;
      uint64_t serial;
      int len;
    } blur_choice;
    struct wl_list blur_sources; // optimized_blur_source.link
    // Layout area where an optimized blur finished re-rendering. Its node was kept visible there for that; the next
    // frame recomputes it, so an opaque window above culls the blur again.
    pixman_region32_t blur_visibility_stale;
    // wlr_scene_update_batch_begin nesting depth, and the regions its node updates defer to the outermost end.
    int update_batch_depth;
    pixman_region32_t batch_update;
    pixman_region32_t batch_damage;
    // The part of batch_damage that lies under live glass.
    pixman_region32_t batch_backdrop_damage;

    // Painted where no node covers the output. A rect matching it exactly
    // is dropped from the render list instead of drawn.
    float background_color[4];
  } WLR_PRIVATE;

  struct {
    // A buffer node gained its first output or lost its last one: opaque nodes above now cover all of it, it left
    // every output, or it shows again. Data: the wlr_scene_buffer.
    struct wl_signal buffer_visibility;
    // A surface took a new input region: what lies at a point changed, and no frame follows from that alone.
    // Data: the wlr_surface.
    struct wl_signal input_region;
  } events;
};

/** A scene-graph node displaying a single surface. */
struct wlr_scene_surface {
  struct wlr_scene_buffer* buffer;
  struct wlr_surface* surface;

  struct {
    struct wlr_box clip; // in scene units
    double scale;        // surface-local units per scene unit
    // What the last commit asked for. A commit that asks for the same leaves the buffer as the compositor cropped it.
    struct wlr_fbox committed_src;
    int committed_width, committed_height;

    struct wlr_addon addon;

    struct wl_listener outputs_update;
    struct wl_listener output_sample;
    struct wl_listener frame_done;
    struct wl_listener surface_destroy;
    struct wl_listener surface_commit;
  } WLR_PRIVATE;
};

/** A scene-graph node displaying a solid-colored rectangle */
struct wlr_scene_rect {
  struct wlr_scene_node node;
  int width, height;
  float color[4];

  struct fx_corner_radii corners;
  bool accepts_input;
  struct clipped_region clipped_region;
  // Skip the draw while opaque content in the siblings above covers the rect.
  bool skip_when_covered;
  // Visual top-to-bottom alpha fall-off, 0 (flat) to 1 (clear at the bottom); steepest near the top.
  float fade;
  // Draw only a ring this many render (device) pixels wide inside the rounded shape; 0 = the clipped region applies.
  int ring;
};

/** A scene-graph node displaying a two-color rounded border in one pass */
struct wlr_scene_border {
  struct wlr_scene_node node;
  int width, height;
  int inner_width, outer_width;
  float inner_color[4];
  float outer_color[4];
  struct clipped_region clipped_region;
  struct fx_corner_radii seam_corners;
  struct fx_corner_radii outer_corners;
};

/** A scene-graph node displaying a shadow */
struct wlr_scene_shadow {
  struct wlr_scene_node node;
  int width, height;
  int corner_radius;
  float color[4];
  float blur_sigma;

  struct clipped_region clipped_region;
};

struct fx_backdrop_probe;

// Glass shapes one blur node draws as one (wlr_scene_blur_set_liquid_merge).
struct wlr_scene_blur_merge {
  int count; // < 2: no merge
  struct wlr_fbox boxes[4]; // node-local
  float radii[4];
  int reach;
};

struct wlr_scene_blur {
  struct wlr_scene_node node;
  int width, height;

  struct fx_corner_radii corners;
  // The negative corner pair of one edge flares across that edge (wlr_scene_blur_set_flare_across).
  bool flare_across;
  struct clipped_region clipped_region;

  float strength;
  float full_strength; // the strength a fade scales toward, 0 = not fading; see wlr_scene_blur_set_full_strength
  float alpha;
  float ignore_alpha;
  float shape_spread; // node px, 0 = no shape; see wlr_scene_blur_set_shape
  float shape_thickness;
  struct fx_glass glass; // role glass; on, it replaces liquid, rim, lens and tint_mix
  float liquid; // liquid glass strength, 0 to 1
  float rim; // specular rim, 0 to 1
  float lens; // sharp backdrop through the rim band, 0 to 1
  float tint_mix[4]; // backdrop pre-mix toward rgb by a (glass density)
  struct wlr_box liquid_box; // node-local; empty = the node box and corners
  struct wlr_fbox liquid_exact; // node-local sub-pixel liquid_box; width 0 = liquid_box as is
  float liquid_radius;
  float liquid_rotation; // radians clockwise about the centre of liquid_exact; liquid_box bounds the rotated shape
  float content_scale; // shown px per surface px (a surface scale motion); rim and band widths follow it
  struct wlr_scene_blur_merge liquid_merge;

  bool should_only_blur_bottom_layer;
  bool fade_from_source; // see wlr_scene_blur_set_fade_from_source
  // Samples the cached bottom-layer blur in frames where nothing but the bottom layers lies under the node, and blurs
  // the live content otherwise. use_cache is that choice for the frame being built; cached_outputs keeps the last
  // choice per output index, so outputs with different content under the node do not repaint each other.
  bool adaptive;
  bool use_cache;
  uint64_t cached_outputs;

  struct linked_node transparency_mask_source;

  struct linked_node front_source; // see wlr_scene_blur_set_front
  float front_strength;

  bool backdrop_sampling;
  bool probe_only; // see wlr_scene_blur_set_probe_only
  bool probe_long; // see wlr_scene_blur_set_probe_long
  struct fx_backdrop_probe* backdrop_probe; // created on the first render with sampling on

  // Layout part of the node that no opaque node above covers; node.visible also has what the node itself keeps drawn.
  pixman_region32_t uncovered;
  bool keeps_backdrop; // the nodes under it stay visible for it to sample
};

/** A scene-graph node telling SceneFX to render the optimized blur */
struct wlr_scene_optimized_blur {
  struct wlr_scene_node node;
  int width, height;

  // The whole node is stale.
  bool dirty;
  // Layout coordinates. Stale parts of the cache that no blur node samples yet.
  pixman_region32_t pending;
  // The cache changed since its full-strength blur was stored, and a still output asked for the frame that stores it.
  bool full_blur_due, settling;
  // Visible parts of the blur nodes that sample the cache, as of scene update_serial.
  pixman_region32_t consumers;
  uint64_t consumers_serial;
  bool consumers_valid;
  // Parts the next frame renders with those the blur nodes sample.
  pixman_region32_t ahead;
};

struct wlr_scene_outputs_update_event {
  struct wlr_scene_output** active;
  size_t size;
};

struct wlr_scene_output_sample_event {
  struct wlr_scene_output* output;
  bool direct_scanout;
  struct wlr_drm_syncobj_timeline* release_timeline;
  uint64_t release_point;
};

struct wlr_scene_frame_done_event {
  struct wlr_scene_output* output;
  struct timespec when;
};

struct wlr_scene_buffer_perspective_shadow {
  float offset_y;
  float blur_sigma;
  // Straight (not premultiplied) colour.
  float color[4];
};

/**
 * A buffer drawn as a flat card seen through a perspective homography.
 * All lengths are card pixels unless stated: the card is `card_width` x `card_height` and the buffer fills it.
 */
struct wlr_scene_buffer_perspective {
  // Row-major 3x3 homography mapping the unit card [0, 1]^2 to the parent tree's coordinates.
  float homography[9];
  float card_width;
  float card_height;
  // Top left, top right, bottom right, bottom left.
  float corner_radii[4];
  float border_width;
  float border_color[4];
  // A band outside the border.
  float halo_width;
  float halo_color[4];
  float hairline_width;
  float hairline_color[4];
  // Drawn under the card, first to last.
  struct wlr_scene_buffer_perspective_shadow shadows[2];
  int shadow_count;
  // The buffer is clear and only the edge shows: what lies inside it is not drawn.
  bool hollow;
};

/** A scene-graph node displaying a buffer */
struct wlr_scene_buffer {
  struct wlr_scene_node node;

  // May be NULL
  struct wlr_buffer* buffer;

  struct {
    struct wl_signal outputs_update; // struct wlr_scene_outputs_update_event
    struct wl_signal output_enter;   // struct wlr_scene_output
    struct wl_signal output_leave;   // struct wlr_scene_output
    struct wl_signal output_sample;  // struct wlr_scene_output_sample_event
    struct wl_signal frame_done;     // struct wlr_scene_frame_done_event
  } events;

  // May be NULL
  wlr_scene_buffer_point_accepts_input_func_t point_accepts_input;

  /**
   * The output that the largest area of this buffer is displayed on.
   * This may be NULL if the buffer is not currently displayed on any
   * outputs.
   */
  struct wlr_scene_output* primary_output;

  float opacity;
  enum wlr_scale_filter_mode filter_mode;
  struct wlr_fbox src_box;
  int dst_width, dst_height;
  enum wl_output_transform transform;
  pixman_region32_t opaque_region;

  enum wlr_color_transfer_function transfer_function;
  enum wlr_color_named_primaries primaries;
  enum wlr_color_encoding color_encoding;
  enum wlr_color_range color_range;

  struct {
    uint64_t active_outputs;
    struct wlr_texture* texture;
    struct wlr_linux_dmabuf_feedback_v1_init_options prev_feedback_options;

    bool own_buffer;
    // Shows a client buffer a second time: its lock does not block in-place texture updates.
    bool mirror;
    int buffer_width, buffer_height;
    bool buffer_is_opaque;
    bool over_black;

    struct wlr_drm_syncobj_timeline* wait_timeline;
    uint64_t wait_point;

    struct wl_listener buffer_release;
    struct wl_listener renderer_destroy;

    // True if the underlying buffer is a wlr_single_pixel_buffer_v1
    bool is_single_pixel_buffer;
    // If is_single_pixel_buffer is set, contains the color of the buffer
    // as {R, G, B, A} where the max value of each component is UINT32_MAX
    uint32_t single_pixel_buffer_color[4];
    // The client was asked for buffers a plane takes after a rejected test, and keeps them while its window composites.
    bool plane_feedback;
    // Monotonic ms of the last two commits that changed at least 1/16 of the buffer, newest first; 0 = none.
    int64_t motion_ms[2];
  } WLR_PRIVATE;

  // Node-local area outside of which the buffer is fully transparent (dsk content region); only valid while
  // has_content_region. Glass above may treat the rest as absent when it picks its blur source.
  pixman_region32_t content_region;
  bool has_content_region;
  // Premultiplied colour drawn over the buffer in its own pass (wlr_scene_buffer_set_tint).
  float tint[4];
  struct wlr_fbox exact_box; // node-local (wlr_scene_buffer_set_exact_box); width 0 = the whole node

  struct fx_corner_radii corners;
  /**
   * Rounded rectangle `corners` describes, in node-relative coordinates. An
   * empty box rounds the buffer's own destination box. While `corners` has a
   * radius the draw is also confined to the box, so a buffer that does not
   * reach a box corner keeps that corner square.
   */
  struct wlr_box corner_box;
  // Part of the destination the source fills (wlr_scene_buffer_set_fill_box); empty = all of it.
  struct wlr_box fill_box;

  // Drawn through the homography; the node's position and size are the bounds of everything it draws. The node
  // casts no opaque region and is never a scanout candidate.
  bool has_perspective;
  struct wlr_scene_buffer_perspective perspective;
  struct linked_node blur;

  /**
   * Additional luminance scaling applied while compositing this buffer.
   * The identity value is 1.0.
   */
  float luminance_multiplier;

  // Optional primary coordinates and luminances. A zero reference leaves the
  // transfer function's default luminances in effect.
  bool has_custom_primaries;
  struct wlr_color_primaries custom_primaries;
  struct wlr_color_luminances luminances;
  // Windows-scRGB uses absolute light on PQ outputs, independent of SDR white.
  bool absolute_luminance;
};

/** A viewport for an output in the scene-graph */
struct wlr_scene_output {
  struct wlr_output* output;
  struct wl_list link; // wlr_scene.outputs
  struct wlr_scene* scene;
  struct wlr_addon addon;

  struct wlr_damage_ring damage_ring;

  int x, y;

  struct {
    struct wl_signal destroy;
  } events;

  struct {
    pixman_region32_t pending_commit_damage;

    uint8_t index;

    /**
     * When scanout is applicable, we increment this every time a frame is rendered until
     * DMABUF_FEEDBACK_DEBOUNCE_FRAMES is hit to debounce the scanout dmabuf feedback. Likewise,
     * when scanout is no longer applicable, we decrement this until zero is hit to debounce
     * composition dmabuf feedback.
     */
    uint8_t dmabuf_feedback_debounce;
    bool prev_scanout;

    bool gamma_lut_changed;
    struct wlr_gamma_control_v1* gamma_lut;
    struct wlr_color_transform* gamma_lut_color_transform;

    struct wlr_color_transform* prev_gamma_lut_color_transform;
    struct wlr_color_transform* prev_supplied_color_transform;
    struct wlr_color_transform* combined_color_transform;

    struct wl_listener output_commit;
    struct wl_listener output_damage;
    struct wl_listener output_needs_frame;

    struct wl_list damage_highlight_regions;

    struct wl_array render_list;

    struct wlr_drm_syncobj_timeline* in_timeline;
    uint64_t in_point;
    struct wlr_drm_syncobj_timeline* out_timeline;
    uint64_t out_point;

    // Fields Andromeda adds must stay after every wlroots field so this
    // struct remains a strict prefix extension of wlroots'. The scene
    // helpers Andromeda reuses from wlroots (wlr_scene_attach_output_layout,
    // wlr_scene_output_layout_add_output) read this struct at wlroots
    // offsets.
    // The part of pending_commit_damage that changes what a live blur shows, with what the blurs below spread; see backdrop_damage_ring.
    pixman_region32_t pending_backdrop_damage;
    // A frame was built and is not committed yet. The late damage came after it was built: its commit leaves that pending.
    bool frame_uncommitted;
    pixman_region32_t late_commit_damage;
    pixman_region32_t late_backdrop_damage;
    // The damage, in output pixels, of the built frame that shows this client buffer: the frame's own damage is in the
    // buffer's pixels. NULL when both are the same.
    pixman_region32_t scanout_damage;
    const struct wlr_buffer* scanout_damage_buffer;
    uint64_t layout_serial; // wlr_scene_output_layout_serial
    float sdr_white_level;
    bool color_transform_dirty;
    bool direct_scanout_enabled;
    // The outcome of the latest frame's scanout attempt, and the buffer it scanned out: NULL without one, and once that
    // buffer's node is destroyed.
    enum wlr_scene_direct_scanout_status direct_scanout_status;
    struct wlr_scene_buffer* direct_scanout_buffer;
    // A screen or cursor effect is set on this output.
    bool output_effects_configured;
    // Pointer key light of glass rims (wlr_scene_output_set_glass_light): layout px; reach 0 = the fixed light.
    struct {
        double x, y;
        float reach;
        float strength;
    } glass_light;
    float hdr_white_point[3];
    bool hdr_white_point_active;
    bool hdr_white_point_cursor_locked;
    struct wl_listener output_destroy;
    bool overlay_planes_enabled;
    // Frames of any backend may use planes (wlr_scene_output_set_planes_for_test).
    bool planes_for_test;
    struct wlr_output_layer* overlay_layer;
    // Holds a covering client buffer with alpha (a maximized video) between the primary and the overlay plane.
    struct wlr_output_layer* overlay_video_layer;
    // Points into the committed state, bottom to top: [0] the video layer, [1] the overlay layer. Both buffers stay
    // locked until the next frame is built.
    struct wlr_output_layer_state overlay_layer_states[2];
    // How the output's buffers hold the desktop since the last frame drawn into one, and what differs from a composite:
    // plane_box (buffer px) is the window's box on its plane, plane_clip where a picture above it draws the nodes below
    // it, plane_draw where that picture draws the window itself. Nodes by identity only: the window, and the buffer on
    // the primary plane.
    enum wlr_scene_plane_layout plane_layout;
    const void* plane_nodes[2];
    struct wlr_box plane_box;
    pixman_region32_t plane_clip;
    pixman_region32_t plane_draw;
    // Content damage of plane_nodes, which the output's buffers show only inside plane_draw; whether a live blur reads
    // it.
    pixman_region32_t plane_content;
    bool plane_content_backdrop;
    // The output buffer drawn last while a window is on a plane: locked, since the next frames may show it again. The
    // in_timeline point ends its drawing.
    struct wlr_buffer* plane_picture;
    uint64_t plane_picture_point;
    // This frame shows plane_picture again: nothing it draws changed, so nothing renders.
    bool plane_picture_reused;
    // A box (buffer px) someone reads from the output's buffer until then (wlr_scene_output_picture_holds).
    struct wlr_box plane_read;
    int64_t plane_read_until_ms;
    // Identity only: a window whose test above the desktop failed; it goes below it until then.
    const void* plane_over_refused;
    int64_t plane_over_refused_until_ms;
    // The one overlay attempt that may modeset (to settle the display clock) is spent.
    bool overlay_modeset_tried;
    // The plane layout of the last overlay test that passed and of a commit that kept the layer on its plane since;
    // identity only. A matching frame skips the atomic test (1-2 ms on i915), re-testing every 120 frames.
    struct wlr_scene_plane_test plane_tested;
    uint8_t plane_untested_frames;
    // The video buffer format and modifier of the last rejected video layer layout, and the overlay attempts left in
    // which such a video takes no layer.
    uint32_t overlay_video_rejected_format;
    uint64_t overlay_video_rejected_modifier;
    uint16_t overlay_video_block;
    // Frames left before the next overlay attempt after a refused commit.
    uint16_t overlay_backoff;
    // The window whose buffers of this format and size no plane took, and how often in a row: it waits longer each time.
    struct {
        const void* window;
        uint32_t format;
        uint64_t modifier;
        int width, height;
        uint8_t times;
        int64_t until_ms;
    } plane_rejected;
    // The frames with layers in a row that passed their test and were then refused.
    uint8_t plane_refusals;
    // Why the latest composited frame did not use overlay planes; NULL when no frame composited a candidate.
    const char* overlay_refusal;
    // The damage that can change what a live blur reads: only this grows by the blur's reach. Damage counts as such
    // unless its node is known to lie above every live blur near it.
    struct wlr_damage_ring backdrop_damage_ring;
    enum wlr_scene_capture_exclusion capture_exclusion;
    // The one buffer that shows all of the last committed frame, locked, and the in_timeline point that ends its
    // drawing. NULL when that frame used other planes too, or did not come from the scene.
    struct wlr_buffer* shown_picture;
    uint64_t shown_picture_point;
    // Identity only: the same for the latest built state.
    const void* built_picture;
    uint64_t built_picture_point;
    // What lies under the rounded corners of a window whose content changes again and again, kept so that a frame which
    // changes only that content does not draw everything under it anew.
    struct {
      const struct wlr_scene_buffer* window; // identity only
      int64_t content_ms;
      uint8_t content_frames; // in a row with nothing else changed there; stops at 2
      pixman_region32_t region; // buffer px
      pixman_region32_t changed; // damage since the last frame, without that of the window's own content
      struct wlr_texture* tiles; // NULL: nothing kept
      struct wl_listener renderer_destroy; // linked while tiles is set
    } corners;
  } WLR_PRIVATE;

  /** Asks the compositor for a frame event when a surface wants a frame callback but shows nothing new. NULL: such a
   * surface makes the output commit a frame. After every wlroots field, like the fields above. */
  void (*request_tick)(struct wlr_output* output);
};

struct wlr_scene_timer {
  int64_t pre_render_duration;
  struct wlr_render_timer* render_timer;
};

/** A layer shell scene helper */
struct wlr_scene_layer_surface_v1 {
  struct wlr_scene_tree* tree;
  struct wlr_layer_surface_v1* layer_surface;

  struct {
    struct wl_listener tree_destroy;
    struct wl_listener layer_surface_destroy;
    struct wl_listener layer_surface_map;
    struct wl_listener layer_surface_unmap;
  } WLR_PRIVATE;
};

/**
 * Immediately destroy the scene-graph node.
 */
void wlr_scene_node_destroy(struct wlr_scene_node* node);
/**
 * Enable or disable this node. If a node is disabled, all of its children are
 * implicitly disabled as well.
 */
void wlr_scene_node_set_enabled(struct wlr_scene_node* node, bool enabled);
/**
 * Leave this node and its children out of captures. The display draws them as
 * usual; they never occlude what lies under them, so a capture can show it.
 */
void wlr_scene_node_set_capture_excluded(struct wlr_scene_node* node, bool excluded);
/**
 * Whether the node or one of its ancestors is left out of captures.
 */
bool wlr_scene_node_capture_excluded(struct wlr_scene_node* node);
/**
 * Whether any node, of any scene, is left out of captures.
 */
bool wlr_scene_any_capture_excluded(void);
/**
 * Set the position of the node relative to its parent.
 */
void wlr_scene_node_set_position(struct wlr_scene_node* node, int x, int y);
/**
 * Move the node right above the specified sibling.
 * Asserts that node and sibling are distinct and share the same parent.
 */
void wlr_scene_node_place_above(struct wlr_scene_node* node, struct wlr_scene_node* sibling);
/**
 * Move the node right below the specified sibling.
 * Asserts that node and sibling are distinct and share the same parent.
 */
void wlr_scene_node_place_below(struct wlr_scene_node* node, struct wlr_scene_node* sibling);
/**
 * Move the node above all of its sibling nodes.
 */
void wlr_scene_node_raise_to_top(struct wlr_scene_node* node);
/**
 * Move the node below all of its sibling nodes.
 */
void wlr_scene_node_lower_to_bottom(struct wlr_scene_node* node);
/**
 * Move the node to another location in the tree.
 */
void wlr_scene_node_reparent(struct wlr_scene_node* node, struct wlr_scene_tree* new_parent);
/**
 * Get the node's layout-local coordinates.
 *
 * True is returned if the node and all of its ancestors are enabled.
 */
bool wlr_scene_node_coords(struct wlr_scene_node* node, int* lx, int* ly);
/**
 * Listen for visual updates to this node or its descendants. The event data
 * points to the changed node. Frame callback requests without visual changes
 * emit nothing. Changes to ancestors are not observed. A visual change may
 * emit more than once. Remove the listener before destroying this node, and
 * do not destroy or reparent the changed node from the callback.
 * Returns false if the observer cannot be allocated.
 */
bool wlr_scene_node_add_update_listener(struct wlr_scene_node* node, struct wl_listener* listener);
/**
 * Between begin and the matching end, geometry and enable changes of nodes defer
 * the visibility pass and output damage to one pass at the outermost end, so N
 * moves cost one scene walk instead of N. Node visibility and buffer outputs
 * are stale until then. Calls nest.
 */
void wlr_scene_update_batch_begin(struct wlr_scene* scene);
void wlr_scene_update_batch_end(struct wlr_scene* scene);
/**
 * Applies what the open batch has deferred so far, for a render inside it. The
 * batch goes on.
 */
void wlr_scene_update_batch_apply(struct wlr_scene* scene);
/**
 * Call `iterator` on each buffer in the scene-graph, with the buffer's
 * position in layout coordinates. The function is called from root to leaves
 * (in rendering order).
 */
void wlr_scene_node_for_each_buffer(
    struct wlr_scene_node* node, wlr_scene_buffer_iterator_func_t iterator, void* user_data
);
/**
 * Import what client buffers show under `node`, disabled nodes included, into
 * `renderer`. Call it when a new renderer takes over, before the old one is
 * destroyed: the client only sends its buffer again when it draws, and the old
 * renderer's textures are what keeps a dma-buf from being reused. A buffer the
 * client has destroyed stays without a texture until the next commit.
 */
void wlr_scene_node_import_client_buffers(struct wlr_scene_node* node, struct wlr_renderer* renderer);
/**
 * Find the topmost node in this scene-graph that contains the point at the
 * given layout-local coordinates. (For surface nodes, this means accepting
 * input events at that point.) Returns the node and coordinates relative to the
 * returned node, or NULL if no node is found at that location.
 */
struct wlr_scene_node* wlr_scene_node_at(struct wlr_scene_node* node, double lx, double ly, double* nx, double* ny);
/** Hit-test while ignoring a subtree, without changing scene visibility or damage. */
struct wlr_scene_node* wlr_scene_node_at_excluding(
    struct wlr_scene_node* node, double lx, double ly, double* nx, double* ny, const struct wlr_scene_node* excluded
);

/**
 * Check that every scene helper resolves into andromedafx rather than libwlroots.
 *
 * andromedafx's scene structs carry trailing fields wlroots knows nothing about,
 * so a node allocated by wlroots is short and andromedafx reads those fields past
 * the end of it. Call this before building a scene: it returns NULL when the
 * helpers are sound, otherwise a message naming the first one that came from
 * elsewhere. The message points at a static buffer and stays valid.
 */
const char* andromedafx_scene_check_helpers(void);

/**
 * Create a new scene-graph.
 *
 * The graph is also a struct wlr_scene_node. Associated resources can be
 * destroyed through wlr_scene_node_destroy().
 */
struct wlr_scene* wlr_scene_create(void);
/**
 * Changes when a node moves, resizes, restacks, shows or hides, or a surface takes a new input region; a same-size
 * buffer commit leaves it.
 */
uint64_t wlr_scene_hit_serial(const struct wlr_scene* scene);
/**
 * Changes when something visible on this output moves, resizes, restacks, shows, hides or changes its look; new content
 * of the same size, a disabled node and a change on another output leave it.
 */
uint64_t wlr_scene_output_layout_serial(const struct wlr_scene_output* scene_output);

// Sets the color painted where no node covers an output. Defaults to opaque
// black. Fully damages every output.
void wlr_scene_set_background_color(struct wlr_scene* scene, const float color[4]);

// Sets the global blur parameters
void wlr_scene_set_blur_data(
    struct wlr_scene* scene, int num_passes, int radius, float noise, float brightness, float contrast, float saturation
);

// Sets the global blur num_passes parameter
void wlr_scene_set_blur_num_passes(struct wlr_scene* scene, int num_passes);

// Sets the global blur radius parameter
void wlr_scene_set_blur_radius(struct wlr_scene* scene, int radius);

// Sets the global blur noise parameter
void wlr_scene_set_blur_noise(struct wlr_scene* scene, float noise);

// Sets the global blur brightness parameter
void wlr_scene_set_blur_brightness(struct wlr_scene* scene, float brightness);

// Sets the global blur contrast parameter
void wlr_scene_set_blur_contrast(struct wlr_scene* scene, float contrast);

// Sets the global blur saturation parameter
void wlr_scene_set_blur_saturation(struct wlr_scene* scene, float saturation);

/**
 * Handles linux_dmabuf_v1 feedback for all surfaces in the scene.
 *
 * Asserts that a struct wlr_linux_dmabuf_v1 hasn't already been set for the scene.
 */
void wlr_scene_set_linux_dmabuf_v1(struct wlr_scene* scene, struct wlr_linux_dmabuf_v1* linux_dmabuf_v1);

/**
 * Handles gamma_control_v1 for all outputs in the scene.
 *
 * Asserts that a struct wlr_gamma_control_manager_v1 hasn't already been set
 * for the scene.
 */
void wlr_scene_set_gamma_control_manager_v1(
    struct wlr_scene* scene, struct wlr_gamma_control_manager_v1* gamma_control
);

/**
 * Handles color_management_v1 feedback for all surfaces in the scene.
 *
 * Asserts that a struct wlr_color_manager_v1 hasn't already been set for the scene.
 */
void wlr_scene_set_color_manager_v1(struct wlr_scene* scene, struct wlr_color_manager_v1* manager);

/**
 * Add a node displaying nothing but its children.
 */
struct wlr_scene_tree* wlr_scene_tree_create(struct wlr_scene_tree* parent);

/**
 * Set the rectangular clip of a scene tree, in coordinates local to the tree.
 *
 * Pass NULL or an empty box to remove the clip. Descendants are constrained to
 * the intersection of every clip above them.
 *
 * The clip is a pure scissor: it constrains rendering, damage, output
 * membership (enter/leave), frame callbacks and hit testing of every
 * descendant, and it never resizes or rescales a buffer, so src_box and
 * dest_size are untouched. It is stored in a wlr_addon on the tree's node.
 */
void wlr_scene_tree_set_clip(struct wlr_scene_tree* tree, const struct wlr_box* clip);

/**
 * Clip a node and its descendants to a region in node-local logical coordinates.
 *
 * This scissor intersects all rectangular tree clips and region clips above it.
 * Pass NULL to remove it. An empty region hides the whole subtree. The caller
 * keeps ownership of the region; its contents are copied. Neither source boxes
 * nor destination sizes change. Rendering, opaque occlusion, damage, output
 * membership, frame callbacks, and hit testing follow the clipped geometry.
 * Returns false on allocation failure, leaving the previous clip unchanged.
 */
bool wlr_scene_node_set_clip_region(struct wlr_scene_node* node, const pixman_region32_t* region);
/**
 * The node's own region clip, or NULL when unset. The returned region belongs
 * to the node and remains valid until its clip changes or the node is destroyed.
 */
const pixman_region32_t* wlr_scene_node_get_clip_region(const struct wlr_scene_node* node);

/**
 * Add a node displaying a single surface to the scene-graph.
 *
 * The child sub-surfaces are ignored. See wlr_scene_subsurface_tree_create()
 *
 * Note that this helper does multiple things on behalf of the compositor. Some
 * of these include protocol implementations where compositors just need to enable
 * the protocols:
 *  - wp_viewporter
 *  - wp_presentation_time
 *  - wp_fractional_scale_v1
 *  - wp_alpha_modifier_v1
 *  - wp_linux_drm_syncobj_v1
 *  - zwp_linux_dmabuf_v1 presentation feedback with wlr_scene_set_linux_dmabuf_v1()
 *
 * This helper will also transparently:
 *  - Send preferred buffer scale¹
 *  - Send preferred buffer transform¹
 *  - Restack xwayland surfaces. See wlr_xwayland_surface_restack()²
 *  - Send output enter/leave events.
 *
 * ¹ Note that scale and transform sent to the surface will be based on the output
 * which has the largest visible surface area. Intelligent visibility calculations
 * influence this.
 * ² xwayland stacking order is undefined when the xwayland surfaces do not
 * intersect.
 */
struct wlr_scene_surface* wlr_scene_surface_create(struct wlr_scene_tree* parent, struct wlr_surface* surface);

/**
 * Set a compositor opacity multiplier in [0, 1] for scene surfaces under node.
 * The multipliers of the node and its ancestors and the committed client alpha
 * multiply into the opacity of each scene surface's buffer.
 *
 * Changed multipliers refresh existing surfaces, including disabled nodes.
 * New surfaces inherit the multiplier when created. Plain scene buffers are
 * unaffected. The multiplier is stored in a node addon, independently of other
 * scenes displaying the same wlr_surface. Returns false on allocation failure.
 */
bool wlr_scene_node_set_surface_opacity(struct wlr_scene_node* node, float opacity);
/**
 * Makes the surfaces under node ignore their clients' opaque regions, so they blend everywhere and cull nothing below
 * (for a client that declares translucent pixels opaque). Returns false on allocation failure.
 */
bool wlr_scene_node_set_surface_opaque_region_ignored(struct wlr_scene_node* node, bool ignored);

struct wlr_scene_surface_color_state {
  // Zero leaves the transfer function unspecified and follows output SDR policy.
  enum wlr_color_transfer_function transfer_function;
  enum wlr_color_named_primaries primaries;
  float luminance_multiplier;
  const struct wlr_color_primaries* custom_primaries;
  struct wlr_color_luminances luminances;
  bool absolute_luminance;
};

typedef void (*wlr_scene_surface_color_resolver_func_t)(
    struct wlr_surface* surface, struct wlr_scene_surface_color_state* state, void* data
);

/**
 * Resolve compositor-managed surface color before applying it to scene buffers.
 * The callback receives the surface's committed wlroots color state and may
 * replace it. It runs when a scene surface is created or reconfigured.
 *
 * Passing NULL removes the resolver. Existing surfaces can be refreshed with
 * wlr_scene_surface_update_color(). Returns false on allocation failure.
 */
bool wlr_scene_set_surface_color_resolver(
    struct wlr_scene* scene, wlr_scene_surface_color_resolver_func_t resolver, void* data
);

/**
 * Apply the surface's resolved committed color, damaging only changed state.
 * This also works for surfaces under disabled scene trees.
 */
void wlr_scene_surface_update_color(struct wlr_scene_surface* surface);

/**
 * If this node represents a wlr_scene_buffer, that buffer will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_buffer.
 */
struct wlr_scene_buffer* wlr_scene_buffer_from_node(struct wlr_scene_node* node);

/**
 * If this node represents a wlr_scene_tree, that tree will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_tree.
 */
struct wlr_scene_tree* wlr_scene_tree_from_node(struct wlr_scene_node* node);

/**
 * If this node represents a wlr_scene_rect, that rect will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_rect.
 */
struct wlr_scene_rect* wlr_scene_rect_from_node(struct wlr_scene_node* node);

/**
 * If this node represents a wlr_scene_border, that border will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_border.
 */
struct wlr_scene_border* wlr_scene_border_from_node(struct wlr_scene_node* node);

/**
 * If this node represents a wlr_scene_shadow, that shadow will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_shadow.
 */
struct wlr_scene_shadow* wlr_scene_shadow_from_node(struct wlr_scene_node* node);

struct wlr_scene_blur* wlr_scene_blur_from_node(struct wlr_scene_node* node);

/**
 * If this buffer is backed by a surface, then the struct wlr_scene_surface is
 * returned. If not, NULL will be returned.
 */
struct wlr_scene_surface* wlr_scene_surface_try_from_buffer(struct wlr_scene_buffer* scene_buffer);

/**
 * Call wlr_surface_send_frame_done() if the surface is visible.
 */
void wlr_scene_surface_send_frame_done(struct wlr_scene_surface* scene_surface, const struct timespec* when);

/**
 * Why a frame of `output` would not answer this surface's frame callbacks, or NULL when it would.
 */
const char* wlr_scene_surface_frame_done_blocker(struct wlr_scene_surface* scene_surface, struct wlr_output* output);

/**
 * Add a node displaying a solid-colored rectangle to the scene-graph.
 *
 * The color argument must be a premultiplied color value.
 */
struct wlr_scene_rect*
wlr_scene_rect_create(struct wlr_scene_tree* parent, int width, int height, const float color[4]);

/**
 * Change the width and height of an existing rectangle node.
 */
void wlr_scene_rect_set_size(struct wlr_scene_rect* rect, int width, int height);

/**
 * Change the corner radius of all corners of an existing rectangle node.
 */
void wlr_scene_rect_set_corner_radius(struct wlr_scene_rect* rect, int corner_radius);

/**
 * Skip drawing the rectangle while opaque content in the sibling nodes above it covers it. The check runs at draw
 * time, so it also holds inside an effect capture of a common ancestor, which transforms both alike.
 */
void wlr_scene_rect_set_skip_when_covered(struct wlr_scene_rect* rect, bool skip);

/**
 * Change the rounded corners of an existing rectangle node.
 */
void wlr_scene_rect_set_corner_radii(struct wlr_scene_rect* rect, struct fx_corner_radii);

/**
 * Sets the region where to clip the rect.
 *
 * For there to be corner rounding of the clipped region, the corner radius and
 * corners must be non-zero.
 *
 * NOTE: The positioning is node-relative.
 */
void wlr_scene_rect_set_clipped_region(struct wlr_scene_rect* rect, struct clipped_region clipped_region);

/**
 * Fade a rounded rect from its full colour at the visual top to (1 - fade) of it at the bottom, so it reads as light
 * from above. Only rects with corner radii use it.
 */
void wlr_scene_rect_set_fade(struct wlr_scene_rect* rect, float fade);

/**
 * Draw only a ring `pixels` render pixels wide just inside the rect's rounded shape, the same width at every output
 * scale (a hairline). 0 restores the clipped region.
 */
void wlr_scene_rect_set_ring(struct wlr_scene_rect* rect, int pixels);

/**
 * Change the color of an existing rectangle node.
 *
 * The color argument must be a premultiplied color value.
 */
void wlr_scene_rect_set_color(struct wlr_scene_rect* rect, const float color[4]);

/**
 * Add a node displaying a two-color rounded border.
 *
 * Colors must be premultiplied. Widths are logical pixels. Geometry is set
 * separately so callers can update every shape field atomically.
 */
struct wlr_scene_border*
wlr_scene_border_create(struct wlr_scene_tree* parent, const float inner_color[4], const float outer_color[4]);

/**
 * The clipped region is the transparent content box and its inner corner radii.
 * Seam and outer radii describe the other two nested contours explicitly.
 */
void wlr_scene_border_set_geometry(
    struct wlr_scene_border* border, int width, int height, int inner_width, int outer_width,
    struct clipped_region clipped_region, struct fx_corner_radii seam_corners, struct fx_corner_radii outer_corners
);

void wlr_scene_border_set_colors(
    struct wlr_scene_border* border, const float inner_color[4], const float outer_color[4]
);

/**
 * Add a node displaying a shadow to the scene-graph.
 */
struct wlr_scene_shadow* wlr_scene_shadow_create(
    struct wlr_scene_tree* parent, int width, int height, int corner_radius, float blur_sigma, const float color[4]
);

/**
 * Change the width and height of an existing shadow node.
 */
void wlr_scene_shadow_set_size(struct wlr_scene_shadow* shadow, int width, int height);

/**
 * Change the corner radius of an existing shadow node.
 */
void wlr_scene_shadow_set_corner_radius(struct wlr_scene_shadow* shadow, int corner_radius);

/**
 * Change the blur_sigma of an existing shadow node.
 */
void wlr_scene_shadow_set_blur_sigma(struct wlr_scene_shadow* shadow, float blur_sigma);

/**
 * Change the color of an existing shadow node.
 */
void wlr_scene_shadow_set_color(struct wlr_scene_shadow* shadow, const float color[4]);

/**
 * Sets the region where to clip the shadow.
 *
 * For there to be corner rounding of the clipped region, the corner radius and
 * corners must be non-zero.
 *
 * NOTE: The positioning is node-relative.
 */
void wlr_scene_shadow_set_clipped_region(struct wlr_scene_shadow* shadow, struct clipped_region clipped_region);

/**
 * Add a node displaying a blur to the scene-graph.
 */
struct wlr_scene_blur* wlr_scene_blur_create(struct wlr_scene_tree* parent, int width, int height);

/**
 * Change the width and height of an existing blur node.
 */
void wlr_scene_blur_set_size(struct wlr_scene_blur* blur, int width, int height);

/**
 * Change the corner radius of all corners of an existing blur node.
 */
void wlr_scene_blur_set_corner_radius(struct wlr_scene_blur* blur, int corner_radius);

/**
 * Change the corners of an existing blur node.
 */
void wlr_scene_blur_set_corner_radii(struct wlr_scene_blur* blur, struct fx_corner_radii);

// True: the two negative (flared) corners of one edge flare across that edge, outward along the two sides; false
// (default): along it.
void wlr_scene_blur_set_flare_across(struct wlr_scene_blur* blur, bool across);

/**
 * Make the blur node only blur the bottom layer of the scene
 */
void wlr_scene_blur_set_should_only_blur_bottom_layer(struct wlr_scene_blur* blur, bool should_only_blur_bottom_layer);

/** Picks the cached or the live blur per frame from what lies under the node (see wlr_scene_blur.adaptive). */
void wlr_scene_blur_set_adaptive(struct wlr_scene_blur* blur, bool adaptive);

/**
 * Set the transparency mask source for the blur, only rendering blur where the
 * Mask source is actually rendering (e.g. skip transparent spaces)
 */
void wlr_scene_blur_set_transparency_mask_source(struct wlr_scene_blur* blur, struct wlr_scene_buffer* source);

/**
 * get the transparency mask source for the blur
 */
struct wlr_scene_buffer* wlr_scene_blur_get_transparency_mask_source(struct wlr_scene_blur* blur);

/**
 * What stands in front of shaped glass (wlr_scene_blur_set_shape): the alpha of `source`, a buffer node over the same
 * box as the mask source, times `strength` hides the glass. NULL = nothing. A node is the front or the mask of one blur.
 */
void wlr_scene_blur_set_front(struct wlr_scene_blur* blur, struct wlr_scene_buffer* source, float strength);

/**
 * Sets the blur alpha from 1.0f -> 0.0f. This adjusts the actual alpha of the blur.
 * Default is 1.0f.
 *
 * Lower values without also adjusting the strength will look off.
 *
 * Can be used combined with strength to create a good-looking
 * fade-out effect.
 */
void wlr_scene_blur_set_alpha(struct wlr_scene_blur* blur, float alpha);

/**
 * Draws the node as role glass. The dark line on its edge lies half outside the shape: a node that shows it is larger
 * than its liquid shape by a pixel on each side.
 */
void wlr_scene_blur_set_glass(struct wlr_scene_blur* blur, const struct fx_glass* glass);

/**
 * Sets the liquid glass strength, 0 to 1: refraction at the rim.
 */
void wlr_scene_blur_set_liquid(struct wlr_scene_blur* blur, float liquid);

/**
 * Sets the specular rim, 0 to 1: the light on the edge, with or without refraction.
 */
void wlr_scene_blur_set_rim(struct wlr_scene_blur* blur, float rim);

/**
 * Sets the lens strength, 0 to 1: the sharp backdrop, displaced, shows through the rim band. Costs a backdrop copy.
 */
void wlr_scene_blur_set_lens(struct wlr_scene_blur* blur, float lens);

/**
 * Mixes the blurred backdrop toward the colour rgb by amount (0 to 1), so a tint over it reads denser.
 */
void wlr_scene_blur_set_tint_mix(struct wlr_scene_blur* blur, const float rgb[3], float amount);

/**
 * For a blur that only blurs the bottom layer: below alpha 1 it draws its sharp source mixed with the blur by alpha,
 * instead of the blur over what lies under it. It is then opaque at every alpha (with strength 1, no transparency
 * mask and no lens), so nothing under it draws. The caller ensures the bottom layers are all that shows under it.
 */
void wlr_scene_blur_set_fade_from_source(struct wlr_scene_blur* blur, bool fade_from_source);

/**
 * Turns backdrop luminance sampling on or off. While on, each render of this node samples its blurred region; the
 * result arrives through wlr_scene_blur_poll_backdrop(). Nothing is sampled on frames that do not draw the node.
 */
void wlr_scene_blur_set_backdrop_sampling(struct wlr_scene_blur* blur, bool enabled);

/** Never blocks. True with luminance when a sample of the blurred backdrop finished since the last poll. */
bool wlr_scene_blur_poll_backdrop(struct wlr_scene_blur* blur, struct fx_backdrop_luminance* luminance);

/** Milliseconds after which to poll again, see fx_backdrop_probe_poll_ms(); 0 when no sample is due. */
int wlr_scene_blur_backdrop_poll_ms(const struct wlr_scene_blur* blur);

/**
 * A probe-only node draws nothing and widens no damage: it blurs its region only on the frames its backdrop sampling
 * takes a sample, for content with no glass that still needs the backdrop's luminance. Needs sampling on.
 */
void wlr_scene_blur_set_probe_only(struct wlr_scene_blur* blur, bool probe_only);

/** Backdrop sampling takes the finer grid of fx_backdrop_probe_set_long(). */
void wlr_scene_blur_set_probe_long(struct wlr_scene_blur* blur, bool probe_long);

/**
 * Sets the shape whose edge gets the liquid rim (node-local, logical px), when it differs from the node box.
 * NULL box = the node box and its corners.
 */
void wlr_scene_blur_set_liquid_shape(struct wlr_scene_blur* blur, const struct wlr_box* box, int radius);

// A sub-pixel liquid shape: the edge, rim and corners move by fractions of a pixel (a press scale).
// `rotation`: radians clockwise about the box centre.
void wlr_scene_blur_set_liquid_shape_exact(
    struct wlr_scene_blur* blur, const struct wlr_fbox* box, float radius, float rotation
);
// The whole pixels that hold an exact shape turned `rotation` radians about its centre; an edge within float noise of a
// whole pixel takes that pixel, so the bounds of a still shape never change.
struct wlr_box wlr_scene_exact_shape_bounds(const struct wlr_fbox* box, double rotation);
// Shown px per surface px of the glass's surface, 1 = unscaled: the rim and band scale with the surface's own drawing.
void wlr_scene_blur_set_content_scale(struct wlr_scene_blur* blur, float scale);
// Draws up to 4 node-local shapes as one glass: their SDFs join by a smooth union within `reach` logical px, and the
// union is the coverage (the node box should be their bounding box). NULL or count < 2 clears it.
void wlr_scene_blur_set_liquid_merge(struct wlr_scene_blur* blur, const struct wlr_scene_blur_merge* merge);

/**
 * Sets the blur strength from 1.0f -> 0.0f. This adjusts how strong the blur is
 * relative to the base 1.0 value.
 *
 * Can be used combined with alpha to create a good-looking
 * fade-out effect.
 */
void wlr_scene_blur_set_strength(struct wlr_scene_blur* blur, float strength);

/**
 * Sets the strength a fade scales toward. While the strength is lower, the node mixes stored blurs of the cached
 * backdrop (sharp, half and full strength) instead of blurring at a new strength each frame.
 */
void wlr_scene_blur_set_full_strength(struct wlr_scene_blur* blur, float full_strength);

/**
 * Skip blurring pixels whose transparency-mask alpha is below this threshold
 * (0.0..1.0). 0.0 blurs the whole node box. Only effective when a
 * transparency mask source is set. Default 0.0.
 */
void wlr_scene_blur_set_ignore_alpha(struct wlr_scene_blur* blur, float ignore_alpha);

/**
 * Role glass in the shape of its transparency mask source, a distance map stretched over the node
 * (dsk_surface_v1.set_glass_mask_shape). Node px: the distance the map holds each way, 0 for no shape, and the width of
 * the shape's thickest part.
 */
void wlr_scene_blur_set_shape(struct wlr_scene_blur* blur, float spread, float thickness);

/**
 * Sets the region where to clip the blur.
 *
 * For there to be corner rounding of the clipped region, the corner radius and
 * corners must be non-zero.
 *
 * NOTE: The positioning is node-relative.
 */
void wlr_scene_blur_set_clipped_region(struct wlr_scene_blur* blur, struct clipped_region clipped_region);

/**
 * If this node represents a wlr_scene_optimized_blur node, that node will
 * be returned. It is not legal to feed a node that does not represent
 * a wlr_scene_optimized_blur.
 */
struct wlr_scene_optimized_blur* wlr_scene_optimized_blur_from_node(struct wlr_scene_node* node);

/**
 * Add a node indicating to the renderer to render optimized blur to the scene-graph.
 * NOTE: Has to be positioned where to draw the optimized blur. This allows
 * for unique effects like only blurring half of the output.
 */
struct wlr_scene_optimized_blur* wlr_scene_optimized_blur_create(struct wlr_scene_tree* parent, int width, int height);

/**
 * Change the width and height of an existing blur node.
 * This calls `wlr_scene_optimized_blur_mark_dirty` as well
 */
void wlr_scene_optimized_blur_set_size(struct wlr_scene_optimized_blur* blur_node, int width, int height);

/**
 * Tells the renderer to re-render the optimized blur.
 * This is very expensive so should only be called when needed.
 *
 * An example use would be to call this when a "static" node changes, like a
 * wallpaper.
 */
void wlr_scene_optimized_blur_mark_dirty(struct wlr_scene_optimized_blur* blur_node);

/** Whether wlr_scene_optimized_blur_settle has work. */
bool wlr_scene_optimized_blur_unsettled(struct wlr_scene_optimized_blur* blur_node);

/**
 * Asks for one frame that renders what still waits in pending and stores the cache's full-strength blur, which the
 * overview shows from its first frame on. Call it when the output is still: the work then happens outside any
 * animation, and a finished cache lets the renderer drop its copy of the wallpaper. Returns false when nothing waits
 * or no blur node samples the cache.
 */
bool wlr_scene_optimized_blur_settle(struct wlr_scene_optimized_blur* blur_node);

/**
 * The cache draws source and the nodes under it: from now on the scene marks the cache itself where such a node is
 * created, moved, resized, shown, hidden, reparented or destroyed (its previous and its new box). The registration
 * ends when source or the blur node is destroyed.
 */
void wlr_scene_optimized_blur_add_source(struct wlr_scene_optimized_blur* blur_node, struct wlr_scene_node* source);

/**
 * Add a node displaying a buffer to the scene-graph.
 *
 * If the buffer is NULL, this node will not be displayed.
 */
struct wlr_scene_buffer* wlr_scene_buffer_create(struct wlr_scene_tree* parent, struct wlr_buffer* buffer);

/**
 * Sets the buffer's backing buffer.
 *
 * If the buffer is NULL, the buffer node will not be displayed.
 */
void wlr_scene_buffer_set_buffer(struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer);

/**
 * Mark a node that shows a client buffer already shown by its surface node (overview, snap assist).
 * Without the mark, each extra lock makes every commit of an shm client allocate and fill a new texture.
 */
void wlr_scene_buffer_set_mirror(struct wlr_scene_buffer* scene_buffer, bool mirror);

/**
 * Sets the buffer's backing buffer with a custom damage region.
 *
 * The damage region is in buffer-local coordinates. If the region is NULL,
 * the whole buffer node will be damaged.
 */
void wlr_scene_buffer_set_buffer_with_damage(
    struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer, const pixman_region32_t* region
);

/**
 * Options for wlr_scene_buffer_set_buffer_with_options().
 */
struct wlr_scene_buffer_set_buffer_options {
  // The damage region is in buffer-local coordinates. If the region is NULL,
  // the whole buffer node will be damaged.
  const pixman_region32_t* damage;

  // Wait for a timeline synchronization point before reading from the buffer.
  struct wlr_drm_syncobj_timeline* wait_timeline;
  uint64_t wait_point;
};

/**
 * Sets the buffer's backing buffer.
 *
 * If the buffer is NULL, the buffer node will not be displayed. If options is
 * NULL, empty options are used.
 */
void wlr_scene_buffer_set_buffer_with_options(
    struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer,
    const struct wlr_scene_buffer_set_buffer_options* options
);

/**
 * Sets the buffer's opaque region. This is an optimization hint used to
 * determine if buffers which reside under this one need to be rendered or not.
 */
void wlr_scene_buffer_set_opaque_region(struct wlr_scene_buffer* scene_buffer, const pixman_region32_t* region);

/**
 * Sets the node-local area outside of which the buffer draws nothing; NULL means everywhere. The render skips the
 * rest; unlike the clip region it changes neither damage nor input.
 */
void wlr_scene_buffer_set_content_region(struct wlr_scene_buffer* scene_buffer, const pixman_region32_t* region);

/**
 * Declares that everything below the buffer is opaque black. A premultiplied buffer over black shows its own color
 * channels, so the buffer is then drawn without blending and culls what lies below it.
 */
void wlr_scene_buffer_set_over_black(struct wlr_scene_buffer* scene_buffer, bool over_black);

/**
 * Draws a premultiplied colour over the buffer's own pixels in the same pass: the result equals a rect of that colour
 * drawn over the buffer and everything beneath it, provided the buffer is opaque where the beneath shows. Alpha is
 * kept.
 */
void wlr_scene_buffer_set_tint(struct wlr_scene_buffer* scene_buffer, const float color[4]);

/**
 * Draws the buffer into `box` (node-local logical px), its edges rounded to device pixels instead of to the logical
 * pixels a node is placed on. The node's own box stays the damaged area and has to hold `box`. NULL draws the whole
 * node.
 */
void wlr_scene_buffer_set_exact_box(struct wlr_scene_buffer* scene_buffer, const struct wlr_fbox* box);

/**
 * Set the source rectangle describing the region of the buffer which will be
 * sampled to render this node. This allows cropping the buffer.
 *
 * If NULL, the whole buffer is sampled. By default, the source box is NULL.
 */
void wlr_scene_buffer_set_source_box(struct wlr_scene_buffer* scene_buffer, const struct wlr_fbox* box);

/**
 * Set the destination size describing the region of the scene-graph the buffer
 * will be painted onto. This allows scaling the buffer.
 *
 * If zero, the destination size will be the buffer size. By default, the
 * destination size is zero.
 */
void wlr_scene_buffer_set_dest_size(struct wlr_scene_buffer* scene_buffer, int width, int height);

/**
 * Set the part of the destination box the source box is drawn into, in
 * node-relative coordinates. The rest of the destination repeats the nearest
 * edge pixels of the source, so a buffer smaller than its box covers it without
 * being stretched. NULL or an empty box fills the whole destination.
 */
void wlr_scene_buffer_set_fill_box(struct wlr_scene_buffer* scene_buffer, const struct wlr_box* box);

/**
 * Set a transform which will be applied to the buffer.
 */
void wlr_scene_buffer_set_transform(struct wlr_scene_buffer* scene_buffer, enum wl_output_transform transform);

/**
 * Sets the opacity of this buffer
 */
void wlr_scene_buffer_set_opacity(struct wlr_scene_buffer* scene_buffer, float opacity);

/**
 * Sets the filter mode to use when scaling the buffer
 */
void wlr_scene_buffer_set_filter_mode(struct wlr_scene_buffer* scene_buffer, enum wlr_scale_filter_mode filter_mode);

/**
 * Sets the corner radius of all corners to round of this buffer
 */
void wlr_scene_buffer_set_corner_radius(struct wlr_scene_buffer* scene_buffer, int radii);

/**
 * Sets the corner radii of this buffer
 */
void wlr_scene_buffer_set_corner_radii(struct wlr_scene_buffer* scene_buffer, struct fx_corner_radii corner_radii);

/**
 * Sets the box the corner radii of this buffer describe, in node-relative
 * coordinates. NULL or an empty box rounds the buffer's own destination box.
 */
void wlr_scene_buffer_set_corner_box(struct wlr_scene_buffer* scene_buffer, const struct wlr_box* box);

/**
 * Draws this buffer as a card through `perspective` (NULL restores the flat draw). The node's position becomes the
 * integer bounds origin of the card, its ring, hairline, shadows and antialiasing, and its destination size those
 * bounds' size, so damage, visibility and culling follow what is drawn. Assumes an output scale of at least 1.
 * Returns false, changing nothing, when the card is degenerate or reaches the eye plane: the caller hides the node.
 */
bool wlr_scene_buffer_set_perspective(
    struct wlr_scene_buffer* scene_buffer, const struct wlr_scene_buffer_perspective* perspective
);

/**
 * Set the buffer's declared transfer function. Zero follows output SDR policy;
 * WLR_COLOR_TRANSFER_FUNCTION_SRGB explicitly selects the piecewise sRGB curve.
 */
void wlr_scene_buffer_set_transfer_function(
    struct wlr_scene_buffer* scene_buffer, enum wlr_color_transfer_function transfer_function
);

void wlr_scene_buffer_set_primaries(struct wlr_scene_buffer* scene_buffer, enum wlr_color_named_primaries primaries);

void wlr_scene_buffer_set_luminance_multiplier(struct wlr_scene_buffer* scene_buffer, float multiplier);

/**
 * Whether one draw on this output can make the window with the glass right behind it: neither the window's texels nor
 * the output's need a colour conversion, and the window is not a crop.
 */
bool wlr_scene_buffer_joins_glass(const struct wlr_scene_buffer* window, const struct wlr_scene_output* output);

/** NULL removes custom coordinates and restores the buffer's named primaries. */
void wlr_scene_buffer_set_custom_primaries(
    struct wlr_scene_buffer* scene_buffer, const struct wlr_color_primaries* primaries
);

/** NULL or a zero reference restores transfer-function luminance defaults. */
void wlr_scene_buffer_set_luminances(
    struct wlr_scene_buffer* scene_buffer, const struct wlr_color_luminances* luminances, bool absolute
);

/** Copy color metadata, including optional coordinates, luminances and YUV state. */
void wlr_scene_buffer_copy_color(struct wlr_scene_buffer* dst, const struct wlr_scene_buffer* src);

void wlr_scene_buffer_set_color_encoding(struct wlr_scene_buffer* scene_buffer, enum wlr_color_encoding encoding);

void wlr_scene_buffer_set_color_range(struct wlr_scene_buffer* scene_buffer, enum wlr_color_range range);

/**
 * Calls the buffer's frame_done signal.
 */
void wlr_scene_buffer_send_frame_done(struct wlr_scene_buffer* scene_buffer, struct wlr_scene_frame_done_event* event);

/**
 * Add a viewport for the specified output to the scene-graph.
 *
 * An output can only be added once to the scene-graph.
 */
struct wlr_scene_output* wlr_scene_output_create(struct wlr_scene* scene, struct wlr_output* output);
/**
 * Destroy a scene-graph output.
 */
void wlr_scene_output_destroy(struct wlr_scene_output* scene_output);
/**
 * Set the output's position in the scene-graph.
 */
void wlr_scene_output_set_position(struct wlr_scene_output* scene_output, int lx, int ly);

/**
 * Enable or disable direct scanout attempts for this scene output.
 *
 * Changing this fully damages and schedules the output.
 */
void wlr_scene_output_set_direct_scanout_enabled(struct wlr_scene_output* scene_output, bool enabled);

/**
 * Allow a window that keeps changing on a plane of its own (enum wlr_scene_plane_layout). Needs direct scanout enabled
 * and a backend with output layers (DRM with WLR_DRM_FORCE_LIBLIFTOFF=1).
 */
void wlr_scene_output_set_overlay_planes_enabled(struct wlr_scene_output* scene_output, bool enabled);

/** Whether a window has a plane of its own, which wlr_scene_output_settle_planes ends. */
bool wlr_scene_output_planes_active(const struct wlr_scene_output* scene_output);

/**
 * The frame last built is not shown: the next one draws everything and tests its planes again. `failed`: it could not
 * be drawn or the display refused it, so a window on a plane is composited for a while; false when only a capture
 * asks for another picture.
 */
void wlr_scene_output_discard_frame(struct wlr_scene_output* scene_output, bool failed);

/** While a window has a plane of its own: the output buffer with the rest of the desktop. Else NULL. */
struct wlr_buffer* wlr_scene_output_picture(const struct wlr_scene_output* scene_output);

/**
 * Whether the output buffer last drawn holds everything shown inside `box` (buffer px). It lacks a window where that is
 * on a plane of its own; the frame this then schedules draws the window there too.
 */
bool wlr_scene_output_picture_holds(struct wlr_scene_output* scene_output, const struct wlr_box* box);

/**
 * Asks for one frame that composites everything again. Call it when the output is still: one plane with one buffer
 * costs the display less than two. A window that changes again gets its plane back.
 */
void wlr_scene_output_settle_planes(struct wlr_scene_output* scene_output);

/**
 * The outcome of the latest frame's direct scanout attempt. Frames that change nothing keep the previous outcome.
 */
enum wlr_scene_direct_scanout_status
wlr_scene_output_direct_scanout_status(const struct wlr_scene_output* scene_output);

/**
 * Why the latest frame with status WLR_SCENE_DIRECT_SCANOUT_COMPOSITED kept the nodes off overlay planes, as a short
 * phrase; NULL for any other status.
 */
const char* wlr_scene_output_overlay_refusal(const struct wlr_scene_output* scene_output);

/**
 * What the latest built frame holds for captures of excluded nodes (options.hide_capture_excluded).
 */
enum wlr_scene_capture_exclusion wlr_scene_output_capture_exclusion(const struct wlr_scene_output* scene_output);

/**
 * The buffer the latest frame scanned out, or NULL. Valid only until the scene changes, so read it right after
 * wlr_scene_output_build_state().
 */
struct wlr_scene_buffer* wlr_scene_output_direct_scanout_buffer(const struct wlr_scene_output* scene_output);

/**
 * The dmabuf a plane gets for the buffer's content: the client's, or the staging copy of a shm buffer. The format is the
 * content's own, also where the plane gets it without its alpha channel. False when no plane can take the content.
 */
bool wlr_scene_buffer_get_plane_dmabuf(
    const struct wlr_scene_buffer* scene_buffer, struct wlr_dmabuf_attributes* attribs
);

/**
 * Draw the whole output again, as after a change of the color transform its
 * frames are built with.
 */
void wlr_scene_output_damage_all(struct wlr_scene_output* scene_output);

/**
 * Set the SDR white level used for PQ input and output normalization.
 *
 * A value of zero selects the transfer function's default reference
 * luminance.
 */
void wlr_scene_output_set_sdr_white_level(struct wlr_scene_output* scene_output, float nits);

/**
 * Select the decoding curve for implicit SDR content and compositor colors on
 * PQ outputs. Supports sRGB and gamma 2.2, with gamma 2.2 as the default.
 * Explicit surface transfer functions and non-PQ outputs are unaffected.
 * Changes invalidate output caches and fully damage and schedule the output.
 * Returns false for an unsupported curve or allocation failure.
 */
bool wlr_scene_output_set_sdr_transfer_function(
    struct wlr_scene_output* scene_output, enum wlr_color_transfer_function transfer_function
);

/** The curve the PQ frames of this output are rendered with. */
enum wlr_color_transfer_function
wlr_scene_output_get_sdr_transfer_function(const struct wlr_scene_output* scene_output);

/**
 * Set the HDR display white point from normalized sRGB-encoded RGB values.
 * The neutral value is {1, 1, 1}. Only PQ outputs are adjusted. The adjustment
 * changes the display transform, preserving HDR highlight range and leaving
 * the SDR capture view unchanged. A non-neutral adjustment requires composition
 * and software cursors. Changing the value fully damages and schedules output.
 */
void wlr_scene_output_set_hdr_white_point(struct wlr_scene_output* scene_output, const float srgb_white[3]);

struct wlr_scene_output_state_options {
  struct wlr_scene_timer* timer;

  /**
   * Make imports of the rendered output buffer expose an SDR capture view
   * when an output color transform is active.
   */
  bool capture_sdr;

  /**
   * Color transform to apply before the output's color transform. Cannot be
   * used when the output has a non-NULL image description set.
   */
  struct wlr_color_transform* color_transform;

  /**
   * Allows use of a custom swapchain. This can be useful when trying out an
   * output configuration. The swapchain dimensions must match the respective
   * wlr_output_state or output size if not specified.
   */
  struct wlr_swapchain* swapchain;

  /**
   * Renders into this buffer instead of one acquired from a swapchain, so its owner keeps a single buffer for the
   * output. The buffer's size must match the output's pending size. Takes precedence over `swapchain`.
   */
  struct wlr_buffer* buffer;

  /**
   * A screencopy or image-copy client will read this frame. With a visible
   * in-place effect excluded from captures, the scene composes an unfiltered
   * frame for it.
   */
  bool effect_capture_pending;

  /**
   * A capture will read this frame and some node is excluded from captures. With one of those visible, the scene
   * composes a copy without it for captures; the display is unchanged.
   */
  bool hide_capture_excluded;

  // Failed animation capture/composition must reject the whole output state.
  bool require_animation_success;
  // Participating roots supply the workspace isolation identities and transition slot.
  // Render each complete output scene, then composite the pair once.
  struct wlr_scene_node *workspace_from, *workspace_to;
  // Render locks taken only to keep animated outputs off direct scanout. An overlay frame still renders every node
  // above the plane buffer, so these locks do not block it.
  int animation_render_locks;

  /**
   * Receives a copy of the composed frame as the display encodes it, without output effects and software cursors.
   * With `hide_capture_excluded` it leaves the excluded nodes out, and is not written when that fails.
   * Redraws the whole frame and keeps it off planes. Its size is that of the frame. `still_written` must be set.
   */
  struct wlr_buffer* still;
  bool* still_written;
};

/**
 * Returns true if scene wants to render a new frame. False, if no new frame
 * is needed and an output commit can be skipped for the current frame.
 */
bool wlr_scene_output_needs_frame(struct wlr_scene_output* scene_output);

/** Damage a box in wlr_output.events.damage coordinates. */
void wlr_scene_output_damage_box(struct wlr_scene_output* scene_output, const struct wlr_box* box);

/**
 * Render and commit an output.
 */
bool wlr_scene_output_commit(
    struct wlr_scene_output* scene_output, const struct wlr_scene_output_state_options* options
);

/**
 * Render and populate given output state.
 */
bool wlr_scene_output_build_state(
    struct wlr_scene_output* scene_output, struct wlr_output_state* state,
    const struct wlr_scene_output_state_options* options
);

/**
 * Retrieve the duration in nanoseconds between the last wlr_scene_output_commit() call and the end
 * of its operations, including those on the GPU that may have finished after the call returned.
 *
 * Returns -1 if the duration is unavailable.
 */
int64_t wlr_scene_timer_get_duration_ns(struct wlr_scene_timer* timer);
void wlr_scene_timer_finish(struct wlr_scene_timer* timer);

/**
 * Call wlr_surface_send_frame_done() on all surfaces in the scene rendered by
 * wlr_scene_output_commit() for which wlr_scene_surface.primary_output
 * matches the given scene_output.
 */
void wlr_scene_output_send_frame_done(struct wlr_scene_output* scene_output, struct timespec* now);
/**
 * Call `iterator` on each buffer in the scene-graph visible on the output,
 * with the buffer's position in layout coordinates. The function is called
 * from root to leaves (in rendering order).
 */
void wlr_scene_output_for_each_buffer(
    struct wlr_scene_output* scene_output, wlr_scene_buffer_iterator_func_t iterator, void* user_data
);
/**
 * Get a scene-graph output from a struct wlr_output.
 *
 * If the output hasn't been added to the scene-graph, returns NULL.
 */
struct wlr_scene_output* wlr_scene_get_scene_output(struct wlr_scene* scene, struct wlr_output* output);

/**
 * Attach an output layout to a scene.
 *
 * The resulting scene output layout allows to synchronize the positions of scene
 * outputs with the positions of corresponding layout outputs.
 *
 * It is automatically destroyed when the scene or the output layout is destroyed.
 */
struct wlr_scene_output_layout*
wlr_scene_attach_output_layout(struct wlr_scene* scene, struct wlr_output_layout* output_layout);

/**
 * Add an output to the scene output layout.
 *
 * When the layout output is repositioned, the scene output will be repositioned
 * accordingly.
 */
void wlr_scene_output_layout_add_output(
    struct wlr_scene_output_layout* sol, struct wlr_output_layout_output* lo, struct wlr_scene_output* so
);

/**
 * Add a node displaying a surface and all of its sub-surfaces to the
 * scene-graph.
 */
struct wlr_scene_tree* wlr_scene_subsurface_tree_create(struct wlr_scene_tree* parent, struct wlr_surface* surface);

/**
 * Sets a cropping region for any subsurface trees that are children of this
 * scene node. The clip coordinate space will be that of the root surface of
 * the subsurface tree, in scene units (see
 * wlr_scene_subsurface_tree_set_scale()).
 *
 * A NULL or empty clip will disable clipping
 */
void wlr_scene_subsurface_tree_set_clip(struct wlr_scene_node* node, const struct wlr_box* clip);

/**
 * Sets how many surface-local units make up one scene unit, for every surface
 * in the subsurface trees under this scene node. Such a surface is shown at
 * 1/scale of its surface size: Xwayland, for one, can draw at an output's
 * physical resolution. Clip boxes stay in scene units, and wlr_scene_node_at()
 * reports surface-local coordinates. The default is 1.
 */
void wlr_scene_subsurface_tree_set_scale(struct wlr_scene_node* node, double scale);

/**
 * Gets the glass tree of the first root subsurface tree under this scene node,
 * creating it on first use: a tree drawn above the root surface's sub-surfaces
 * placed below it and under the surface itself, at the surface origin in scene
 * units, cropped to the tree's clip. It lives as long as the subsurface tree. NULL when no root subsurface
 * tree is under the node.
 */
struct wlr_scene_tree* wlr_scene_subsurface_tree_get_glass_tree(struct wlr_scene_node* node);

/**
 * Gets the size a scene surface is shown at, in scene units: its surface size
 * divided by its scale (see wlr_scene_subsurface_tree_set_scale()).
 */
void wlr_scene_surface_get_size(const struct wlr_scene_surface* surface, int* width, int* height);

/**
 * The next commit or clip change of the surface sets its buffer's source, size and fill again, also when they are what
 * the last commit asked for. Call it when the compositor stops cropping the buffer itself.
 */
void wlr_scene_surface_end_crop(struct wlr_scene_surface* surface);

/**
 * Add a node displaying an xdg_surface and all of its sub-surfaces to the
 * scene-graph.
 *
 * The origin of the returned scene-graph node will match the top-left corner
 * of the xdg_surface window geometry.
 */
struct wlr_scene_tree* wlr_scene_xdg_surface_create(struct wlr_scene_tree* parent, struct wlr_xdg_surface* xdg_surface);

/**
 * Add a node displaying a layer_surface_v1 and all of its sub-surfaces to the
 * scene-graph.
 *
 * The origin of the returned scene-graph node will match the top-left corner
 * of the layer surface.
 */
struct wlr_scene_layer_surface_v1*
wlr_scene_layer_surface_v1_create(struct wlr_scene_tree* parent, struct wlr_layer_surface_v1* layer_surface);

/**
 * Configure a layer_surface_v1, position its scene node in accordance to its
 * current state, and update the remaining usable area.
 *
 * full_area represents the entire area that may be used by the layer surface
 * if its exclusive_zone is -1, and is usually the output dimensions.
 * usable_area represents what remains of full_area that can be used if
 * exclusive_zone is >= 0. usable_area is updated if the surface has a positive
 * exclusive_zone, so that it can be used for the next layer surface.
 */
void wlr_scene_layer_surface_v1_configure(
    struct wlr_scene_layer_surface_v1* scene_layer_surface, const struct wlr_box* full_area, struct wlr_box* usable_area
);

/**
 * Add a node displaying a drag icon and all its sub-surfaces to the
 * scene-graph.
 */
struct wlr_scene_tree* wlr_scene_drag_icon_create(struct wlr_scene_tree* parent, struct wlr_drag_icon* drag_icon);

#endif
