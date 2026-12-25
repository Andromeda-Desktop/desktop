#include "render/color.h"

#include <andromedafx/render/color_profile.h>
#include <stdlib.h>
#include <wlr/util/log.h>

struct wlr_color_transform* wlr_color_transform_init_linear_to_icc(const void* data, size_t size) {
  wlr_log(
      WLR_ERROR,
      "Cannot create color transform from ICC profile: "
      "LCMS2 is compile-time disabled"
  );
  return NULL;
}

struct wlr_color_transform*
fx_color_transform_init_display_icc(const void* data, size_t size, char* name, size_t name_size) {
  wlr_log(WLR_ERROR, "Cannot use an ICC profile: built without lcms2");
  return NULL;
}

struct wlr_color_transform* fx_color_transform_init_display_primaries(const struct wlr_color_primaries* primaries) {
  wlr_log(WLR_ERROR, "Cannot use the display's own colors: built without lcms2");
  return NULL;
}

struct wlr_color_transform_lcms2* color_transform_lcms2_from_base(struct wlr_color_transform* tr) {
  abort(); // unreachable
}

void color_transform_lcms2_finish(struct wlr_color_transform_lcms2* tr) {
  abort(); // unreachable
}

void color_transform_lcms2_eval(struct wlr_color_transform_lcms2* tr, float out[static 3], const float in[static 3]) {
  abort(); // unreachable
}
