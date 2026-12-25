#pragma once

#include <wlr/types/wlr_buffer.h>

/**
 * A second buffer on the memory of `source` whose format declares the alpha channel, for a plane that blends the screen
 * buffer over another plane, or hides it, for a plane that shows an opaque window: some planes take no 10-bit format
 * with alpha, and some (Skylake) round while they blend. Returns `source` itself when its format already is that one,
 * and NULL for other formats and without a dmabuf. The result is locked, and keeps `source` locked while anyone holds
 * it.
 */
struct wlr_buffer* format_view_lock(struct wlr_buffer* source, bool alpha);

/** The buffer `buffer` is a view of, or `buffer` itself. */
struct wlr_buffer* format_view_source(struct wlr_buffer* buffer);

/** The view format_view_lock made of `source`, or NULL. */
struct wlr_buffer* format_view_find(struct wlr_buffer* source);
