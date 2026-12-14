#ifndef ANDROMEDAFX_TYPES_CARD_BAKE_H
#define ANDROMEDAFX_TYPES_CARD_BAKE_H

#include <pixman.h>
#include <wayland-server-core.h>
#include <wlr/util/box.h>

struct wlr_allocator;
struct wlr_buffer;
struct wlr_output;
struct wlr_renderer;
struct wlr_scene;

struct andromedafx_card_bake_event {
  struct wlr_buffer* buffer;
  const pixman_region32_t* damage;
};

/**
 * A fixed region of the scene rendered into its own offscreen buffer. The region lies where no real output does, so
 * only the bake draws it. It re-renders when scene damage reaches it and hands out the finished buffer.
 */
struct andromedafx_card_bake {
  // The offscreen output that draws the region; scene frame_done events name it.
  struct wlr_output* output;
  struct {
    // struct andromedafx_card_bake_event*: the buffer is valid for the emit; lock it to keep it.
    struct wl_signal baked;
  } events;
};

struct andromedafx_card_bake* andromedafx_card_bake_create(
    struct wlr_scene* scene, struct wl_event_loop* event_loop, struct wlr_allocator* allocator,
    struct wlr_renderer* renderer
);

void andromedafx_card_bake_destroy(struct andromedafx_card_bake* bake);

/**
 * Points the bake at `region` (scene coordinates) at `scale` buffer pixels per scene pixel. The next render, a flush or
 * the output's frame, draws it; an unchanged call does nothing. Returns false when the region or scale is invalid.
 */
bool andromedafx_card_bake_set_region(struct andromedafx_card_bake* bake, const struct wlr_box* region, float scale);

/**
 * While frozen the bake renders nothing, so its buffer keeps the last image whatever happens to the region's content.
 * Unfreezing renders on the next flush or frame if the region changed meanwhile.
 */
void andromedafx_card_bake_set_frozen(struct andromedafx_card_bake* bake, bool frozen);

/**
 * Renders now if the region changed or scene damage reached it, and emits `baked`. Returns false when there is nothing
 * to render into or the render failed.
 */
bool andromedafx_card_bake_flush(struct andromedafx_card_bake* bake);

#endif
