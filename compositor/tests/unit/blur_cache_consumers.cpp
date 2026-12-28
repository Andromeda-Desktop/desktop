// The stored blur of the bottom layers is redrawn only where glass above it samples it. Glass below it (a desktop
// widget) blurs live: a change beside such glass must not redraw the stored blur under it.
#include "check.h"

// clang-format off
// See keybind_parse.cpp: <cmath> must precede the wayland chain.
#include <cmath> // IWYU pragma: keep
#include "wlr.h"
// clang-format on

extern "C" {
#include <wlr/backend/headless.h>
#include <wlr/interfaces/wlr_buffer.h>
}

namespace {

  constexpr wlr_buffer_impl kTestBufferImpl = {
      .destroy = [](wlr_buffer* buffer) { wlr_buffer_finish(buffer); },
      .get_dmabuf = nullptr,
      .get_shm = nullptr,
      .begin_data_ptr_access = nullptr,
      .end_data_ptr_access = nullptr,
  };

  constexpr int kWidth = 1280;
  constexpr int kHeight = 720;
  constexpr int kGlassX = 400;

  bool damagesGlass(const wlr_scene_output* output) {
    pixman_region32_t hit;
    pixman_region32_init(&hit);
    pixman_region32_intersect_rect(&hit, &output->damage_ring.current, kGlassX, 0, 200, 200);
    const bool any = pixman_region32_not_empty(&hit);
    pixman_region32_fini(&hit);
    return any;
  }

} // namespace

ANDROMEDA_TEST(onlyGlassAboveTheStoredBlurSamplesIt) {
  wl_display* display = wl_display_create();
  wlr_backend* backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
  wlr_output* output = wlr_headless_add_output(backend, kWidth, kHeight);
  CHECK(output != nullptr);
  wlr_scene* scene = wlr_scene_create();
  wlr_scene_output* sceneOutput = wlr_scene_output_create(scene, output);
  wlr_scene_set_blur_data(scene, 4, 20, 0, 1, 1, 1);

  wlr_scene_tree* bottom = wlr_scene_tree_create(&scene->tree);
  wlr_buffer content{};
  wlr_buffer_init(&content, &kTestBufferImpl, 100, 100);
  wlr_scene_buffer* neighbour = wlr_scene_buffer_create(bottom, &content);
  wlr_scene_node_set_position(&neighbour->node, kGlassX - 105, 0);
  wlr_scene_blur* card = wlr_scene_blur_create(bottom, 200, 200);
  wlr_scene_blur_set_adaptive(card, true);
  wlr_scene_node_set_position(&card->node, kGlassX, 0);

  wlr_scene_optimized_blur* cache = wlr_scene_optimized_blur_create(&scene->tree, kWidth, kHeight);
  wlr_scene_optimized_blur_add_source(cache, &bottom->node);
  cache->dirty = false; // as after the first frame, which stores it whole

  pixman_region32_clear(&sceneOutput->damage_ring.current);
  wlr_scene_node_set_enabled(&neighbour->node, false);
  CHECK(pixman_region32_not_empty(&sceneOutput->damage_ring.current));
  CHECK(!damagesGlass(sceneOutput));

  wlr_scene_blur* panel = wlr_scene_blur_create(&scene->tree, 200, 200);
  wlr_scene_blur_set_adaptive(panel, true);
  wlr_scene_node_set_position(&panel->node, kGlassX, 0);
  pixman_region32_clear(&sceneOutput->damage_ring.current);
  wlr_scene_node_set_enabled(&neighbour->node, true);
  CHECK(damagesGlass(sceneOutput));

  wlr_scene_node_destroy(&scene->tree.node);
  wlr_buffer_drop(&content);
  wlr_backend_destroy(backend);
  wl_display_destroy(display);
}

int main() { return RUN_TESTS(); }
