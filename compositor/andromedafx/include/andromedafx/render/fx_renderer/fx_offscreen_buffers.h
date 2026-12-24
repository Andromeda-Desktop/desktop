#ifndef _FX_OFFSCREEN_BUFFERS_H
#define _FX_OFFSCREEN_BUFFERS_H

#include <pixman.h>
#include <stdbool.h>
#include <stdint.h>
#include <andromedafx/render/effect.h>
#include <andromedafx/types/fx/blur_data.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/addon.h>
#include <wlr/util/box.h>

// Scratch buffers sized to the current render target.
struct fx_target_buffers {
  // Half of the target's width and height: blur swaps between the two every time it scales the image, and a draw makes
  // the full-size blur from them itself.
  struct fx_framebuffer* effects_buffer;
  struct fx_framebuffer* effects_buffer_swapped;
  // The full-size blur, for a draw that cannot do that
  struct fx_framebuffer* finished_blur;
  // Copy of the target under an in-place effect, which the program samples
  struct fx_framebuffer* in_place_source;
  // Sharp backdrop under liquid shapes, copied per shape rectangle for the lens
  struct fx_framebuffer* lens_source;
  struct fx_framebuffer* animation_buffers[FX_ANIMATION_DEPTH];
  struct fx_framebuffer* animation_backdrop;
};

/** A buffer fx_renderer_trim_frame_buffers dropped. */
struct fx_trimmed_buffer {
  struct fx_framebuffer** slot;
  int width, height;
  uint32_t format;
};

/**
 * Per-output renderer framebuffers. Each buffer is allocated on first use and
 * kept until it is no longer needed, no frame used it for a while
 * (fx_renderer_trim_frame_buffers) or the output goes away.
 */
struct fx_offscreen_buffers {
  struct wl_list link; // fx_renderer.offscreen_buffers
  struct wlr_addon addon;
  struct wlr_output* screen; // the output the addon belongs to
  // What the idle trim dropped, for fx_renderer_restore_frame_buffer: 4 buffers per target set and the saved pixels.
  struct fx_trimmed_buffer trimmed[9];
  size_t trimmed_len;
  bool trimmed_screen_buffer;
  struct fx_renderer* renderer;
  // Allocator of the output the buffers belong to
  struct wlr_allocator* allocator;

  // Nearest-filtered spectrum, allocated only for an audio-reading shader.
  unsigned audio_texture;
  uint8_t audio_bands[FX_AUDIO_BANDS];

  // Linear-light composition target shared by the output swapchain
  struct fx_framebuffer* blend_buffer;
  bool blend_valid;
  uint64_t blend_generation;
  // sdr_tf the blend buffer was last composited with
  enum wlr_color_transfer_function blend_sdr_tf;
  // SDR view shared by capture of an HDR output, encoded with the pass sdr_tf
  struct fx_framebuffer* sdr_capture_buffer;
  uint64_t sdr_capture_generation;

  // The sharp backdrop that optimized blurs read
  struct fx_framebuffer* optimized_no_blur_buffer;
  // The live texture it holds pixel for pixel (a still wallpaper), else NULL. Once idle that texture samples this
  // buffer instead of its own copy (fx_renderer_share_backdrops); a later render then goes to another buffer.
  struct fx_texture* optimized_source_copy;
  // Whether it holds a completed render
  bool optimized_blur_valid;
  // Pixels of it that were re-rendered; read by tests
  uint64_t optimized_blur_pixels;
  // sdr_tf it was rendered in linear light with, or 0 when it holds encoded values
  enum wlr_color_transfer_function optimized_blur_sdr_tf;
  // Bumped each time it is re-rendered or replaced.
  uint64_t optimized_blur_generation;
  uint64_t optimized_blur_rebuilt_frame; // `frame` at the last generation bump
  // optimized_no_blur_buffer blurred at one settled strength and blur data per slot, inside the slot's valid region,
  // while the slot generation equals optimized_blur_generation: glass over a still backdrop composites it instead of
  // blurring again each frame. The buffer has half of the output's width and height (blur_stores_half), and a slot has
  // none until its strength settles. One slot per strength, so a whole-output render of one never evicts another. A
  // partial rebuild removes only its blur reach from the valid region.
  struct fx_strength_blur {
    struct fx_framebuffer* buffer;
    uint64_t generation;
    uint64_t last_used; // strength_blur_clock at the last lookup; the least recent slot is reused
    uint64_t since; // frame at which the slot took this strength
    bool held; // looked up in a frame after since: a settled strength, not one step of a fade
    float strength;
    struct blur_data data;
    pixman_region32_t valid; // output buffer coordinates
  } strength_blurs[6];
  uint64_t strength_blur_clock;
  // Box shadow shapes drawn once and then copied: the analytic shader takes 4 erf samples per pixel, and a panel of
  // tiles draws ~0.5 MP of shadow per frame. An entry is filled when its key repeats within two passes, so a shadow that
  // changes size every frame never fills one. Alpha is not in the key: the copy multiplies it.
  struct fx_shadow_cache {
    struct fx_shadow_key {
      int width, height, radius;
      float sigma;
      float inset; // the caster is the box shrunk by this on every side
      float rgb[3];
      struct wlr_box cut; // clipped region relative to the shadow box
      float cut_radii[4];
      bool linear;
    } key;
    struct fx_framebuffer* buffer;
    bool filled;
    uint64_t last_used; // frame
  } shadows[32];
  // The outline of role glass by its shape (glass.frag), drawn once: the band along an edge costs ten times the face,
  // and only its colours change from frame to frame. The middle of a side is one px, so shapes that differ in length
  // alone share a map. Filled when its key repeats within two passes, as a shadow is.
  struct fx_glass_outline {
    struct fx_glass_outline_key {
      int width, height; // of one of the map's two halves
      float shape[4];    // x, y, width, height on the map
      float radius;
      float scale;
      float bezel, bend, side, line_width; // logical px
      float up[2];
    } key;
    struct fx_framebuffer* buffer;
    bool filled;
    uint64_t last_used; // frame
  } glass_outlines[16];
  uint64_t frame; // output render passes begun
  // Contains the original pixels to draw over the areas where artifact are visible
  struct fx_framebuffer* blur_saved_pixels_buffer;
  // Sized to the output
  struct fx_target_buffers output;
  // Sized to a group capture and everything nested in it, so a group capture
  // never resizes the output set. Dropped after a pass that uses none.
  struct fx_target_buffers group;
};

void fx_offscreen_buffers_destroy(struct fx_offscreen_buffers* fbos);
void fx_offscreen_buffers_clear_group(struct fx_offscreen_buffers* fbos);
struct fx_offscreen_buffers* fx_offscreen_buffers_try_get(struct wlr_output* output);
void fx_offscreen_buffers_invalidate_blend(struct wlr_output* output);
void fx_renderer_clear_animation_buffers(struct wlr_output* output);

#endif
