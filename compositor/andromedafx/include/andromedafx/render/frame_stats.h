#ifndef ANDROMEDAFX_RENDER_FRAME_STATS_H
#define ANDROMEDAFX_RENDER_FRAME_STATS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Effect work of the frames built since the last take; the frame log (ANDROMEDA_FRAME_LOG) prints it per frame.
// Pixel counts are render-target pixels.
struct fx_frame_stats {
  uint32_t blurs;             // live or optimized blur nodes drawn
  uint64_t blur_px;           // area each blur read (damage expanded by the kernel), summed
  uint32_t lens;              // lens copies
  uint64_t lens_px;
  uint32_t backdrop_rebuilds; // animation_backdrop rebuilds inside captured groups
  uint64_t backdrop_px;
  uint32_t fp16_passes;       // passes through the FP16 blend buffer (colour transform)
  uint32_t rects;             // solid-fill boxes drawn as quads (not glClear)
  uint64_t rect_px;
  uint32_t card_bakes;   // offscreen card bakes rendered
  uint64_t card_bake_px; // render-target pixels of those bakes
  uint64_t shm_copy_px;  // client pixels copied from shm buffers into staging slots
  uint32_t tile_draws;   // frames that drew a window's corners over saved tiles
};

struct fx_frame_stats fx_frame_stats_take(void);

// Counts `px` client pixels copied into a staging slot.
void fx_frame_stats_add_shm_copy(uint64_t px);

// Counts one card bake render of `px` render-target pixels.
void fx_frame_stats_add_card_bake(uint64_t px);

// Total time the CPU blocked in render-fence waits since start, in ns; never resets.
uint64_t fx_fence_wait_ns(void);

#ifdef __cplusplus
}
#endif

#endif
