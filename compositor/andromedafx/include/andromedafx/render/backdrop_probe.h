#ifndef ANDROMEDAFX_RENDER_BACKDROP_PROBE_H
#define ANDROMEDAFX_RENDER_BACKDROP_PROBE_H

#include <stdbool.h>

struct wlr_box;
struct wlr_renderer;
struct wlr_texture;

/**
 * Measures the mean luminance of a blurred backdrop without stalling the GPU. A blur pass that carries a probe draws a
 * 4x2 sample grid of its blurred region into the probe and fences it; fx_backdrop_probe_poll() reads the samples only
 * after the fence signalled.
 */
struct fx_backdrop_probe;

/** Luminances of one sample grid, 0 to 1, display-encoded: the mean; the lower and upper quartile, which only what lies
 * behind most of the region moves; the darkest and the brightest sample; FX_BACKDROP_SAMPLES of them evenly out of the
 * whole list, darkest first, to measure several regions as one; and the grid they were taken on, each at the middle of
 * its cell, row by row from the top left, to leave some of them out (all 0 from a long probe). */
enum { FX_BACKDROP_COLUMNS = 4, FX_BACKDROP_ROWS = 2, FX_BACKDROP_SAMPLES = FX_BACKDROP_COLUMNS * FX_BACKDROP_ROWS };
struct fx_backdrop_luminance {
  float mean;
  float lower;
  float upper;
  float darkest;
  float brightest;
  float samples[FX_BACKDROP_SAMPLES];
  float grid[FX_BACKDROP_SAMPLES];
};

struct fx_backdrop_probe* fx_backdrop_probe_create(struct wlr_renderer* renderer);
void fx_backdrop_probe_destroy(struct fx_backdrop_probe* probe);

/** A long probe samples its region at 32 places along the longer side instead of 4: for bare text on a whole bar. */
void fx_backdrop_probe_set_long(struct fx_backdrop_probe* probe, bool is_long);

/** The renderer the probe samples with; NULL after that renderer was destroyed. */
struct wlr_renderer* fx_backdrop_probe_renderer(const struct fx_backdrop_probe* probe);

/**
 * Milliseconds after which the caller polls again: a captured sample waits for its fence, or the backdrop changed and
 * the probe asks for a redraw then. 0 when it waits for neither.
 */
int fx_backdrop_probe_poll_ms(const struct fx_backdrop_probe* probe);

/**
 * True when the probe needs a redraw to measure a backdrop that changed; clears the mark, so the caller damages the
 * probed region once and an undrawn node never keeps redrawing.
 */
bool fx_backdrop_probe_take_redraw(struct fx_backdrop_probe* probe);

/**
 * Samples box (texture px, top-left origin, clipped to the texture) of a finished frame, outside any render pass; each
 * sample is the mean of its cell, so text reads as the page around it. Submits at once and never blocks. False when the
 * probe has a sample in flight, the render thread holds the context, or the texture cannot be read (YUV video).
 */
bool fx_backdrop_probe_sample(struct fx_backdrop_probe* probe, struct wlr_texture* texture, const struct wlr_box* box);

/** True while a captured sample waits for its fence. */
bool fx_backdrop_probe_pending(const struct fx_backdrop_probe* probe);

/**
 * Never blocks. Returns true and sets luminance when a captured sample finished.
 * Makes the renderer's EGL context current and restores the previous one.
 */
bool fx_backdrop_probe_poll(struct fx_backdrop_probe* probe, struct fx_backdrop_luminance* luminance);

#endif
