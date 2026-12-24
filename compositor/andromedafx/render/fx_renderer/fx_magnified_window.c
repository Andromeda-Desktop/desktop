#include "render/pass.h"

#include <andromedafx/render/magnified_window.h>

#include <math.h>

static struct fx_corner_fradii rounded(float radius) {
  return (struct fx_corner_fradii){radius, radius, radius, radius};
}

void fx_render_pass_add_magnified_window(struct wlr_render_pass* wlr_pass, const struct fx_magnified_window* window) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(wlr_pass);
  const struct fx_corner_fradii corners = rounded((float)window->corner_radius);
  const struct clipped_fregion shape = {.area = window->dst, .corners = corners};

  for (size_t i = 0; i < sizeof(window->shadows) / sizeof(window->shadows[0]); i++) {
    const int blur = window->shadows[i].blur;
    if (blur <= 0 || window->shadows[i].color.a <= 0.0F) {
      continue;
    }
    const struct fx_render_box_shadow_options shadow = {
        .box =
            {
                .x = window->dst.x + window->shadows[i].offset_x - blur,
                .y = window->dst.y + window->shadows[i].offset_y - blur,
                .width = window->dst.width + 2 * blur,
                .height = window->dst.height + 2 * blur,
            },
        .clipped_region = shape,
        .blur_sigma = (float)blur,
        .corner_radius = window->corner_radius,
        .color = window->shadows[i].color,
    };
    fx_render_pass_add_box_shadow(pass, &shadow);
  }

  const struct fx_render_texture_options content = {
      .base =
          {
              .texture = window->texture,
              .src_box = window->src,
              .dst_box = window->dst,
              .filter_mode = WLR_SCALE_FILTER_BILINEAR,
          },
      .corners = corners,
      .ignore_alpha = true,
  };
  fx_render_pass_add_texture(pass, &content);

  const int ring = window->ring;
  if (ring <= 0) {
    return;
  }
  const struct fx_render_rounded_rect_options edge = {
      .base = {.box = window->dst, .color = window->ring_color},
      .corners = corners,
      .clipped_region =
          {
              .area =
                  {
                      .x = window->dst.x + ring,
                      .y = window->dst.y + ring,
                      .width = window->dst.width - 2 * ring,
                      .height = window->dst.height - 2 * ring,
                  },
              .corners = rounded(fmaxf(0.0F, (float)(window->corner_radius - ring))),
          },
  };
  fx_render_pass_add_rounded_rect(pass, &edge);
}
