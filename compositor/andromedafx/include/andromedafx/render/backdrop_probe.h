#ifndef ANDROMEDAFX_RENDER_BACKDROP_PROBE_H
#define ANDROMEDAFX_RENDER_BACKDROP_PROBE_H

#include <stdbool.h>

struct wlr_renderer;

/**
 * Measures the mean luminance of a blurred backdrop without stalling the GPU. A blur pass that carries a probe draws a
 * 4x2 sample grid of its blurred region into the probe and fences it; fx_backdrop_probe_poll() reads the samples only
 * after the fence signalled.
 */
struct fx_backdrop_probe;

/** Luminances of one sample grid, 0 to 1, display-encoded: the mean; the second darkest and second brightest
 * sample, so one small spot (an eighth of the region) does not set the extremes; the median, and the lower and upper
 * quartile, which only what lies behind most of the region moves; and all samples, darkest first, to measure several
 * regions as one. */
enum { FX_BACKDROP_SAMPLES = 8 };
struct fx_backdrop_luminance {
  float mean;
  float darkest;
  float brightest;
  float median;
  float lower;
  float upper;
  float samples[FX_BACKDROP_SAMPLES];
};

struct fx_backdrop_probe* fx_backdrop_probe_create(struct wlr_renderer* renderer);
void fx_backdrop_probe_destroy(struct fx_backdrop_probe* probe);

/** The renderer the probe samples with; NULL after that renderer was destroyed. */
struct wlr_renderer* fx_backdrop_probe_renderer(const struct fx_backdrop_probe* probe);

/** True while a pass redrew the backdrop that the last sample did not see. */
bool fx_backdrop_probe_stale(const struct fx_backdrop_probe* probe);

/**
 * True once a stale probe may capture again; clears the mark, so the caller damages the probed region once and an
 * undrawn node never keeps redrawing.
 */
bool fx_backdrop_probe_take_stale(struct fx_backdrop_probe* probe);

/** True while a captured sample waits for its fence. */
bool fx_backdrop_probe_pending(const struct fx_backdrop_probe* probe);

/**
 * Never blocks. Returns true and sets luminance when a captured sample finished.
 * Makes the renderer's EGL context current and restores the previous one.
 */
bool fx_backdrop_probe_poll(struct fx_backdrop_probe* probe, struct fx_backdrop_luminance* luminance);

#endif
