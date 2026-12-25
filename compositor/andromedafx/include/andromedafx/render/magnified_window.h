#ifndef ANDROMEDAFX_RENDER_MAGNIFIED_WINDOW_H
#define ANDROMEDAFX_RENDER_MAGNIFIED_WINDOW_H

#ifdef __cplusplus
extern "C" {
#endif

#include <wlr/render/pass.h>
#include <wlr/util/box.h>

struct wlr_texture;

// A rounded window over the pass showing `src` of `texture` in `dst`, with shadows around it and a ring inside its
// edge. Lengths are in buffer pixels, colors premultiplied; a shadow with no alpha is not drawn.
struct fx_magnified_window {
  struct wlr_texture* texture;
  struct wlr_fbox src;
  struct wlr_box dst;
  int corner_radius;
  int ring;
  struct wlr_render_color ring_color;
  struct {
    int blur;
    int offset_x;
    int offset_y;
    struct wlr_render_color color;
  } shadows[2];
};

// `pass` comes from the fx renderer.
void fx_render_pass_add_magnified_window(struct wlr_render_pass* pass, const struct fx_magnified_window* window);

#ifdef __cplusplus
}
#endif

#endif
