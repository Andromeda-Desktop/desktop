// The buffer an output scanned out last is read again at the start of the next frame, before a build replaces it. A window
// or lock surface can be destroyed in between: the output must not keep its node.
#include "check.h"

// clang-format off
// See keybind_parse.cpp: <cmath> must precede the wayland chain.
#include <cmath> // IWYU pragma: keep
#include "wlr.h"
// clang-format on

extern "C" {
#include <wlr/backend/headless.h>
}

ANDROMEDA_TEST(aDestroyedNodeIsNoScanoutBuffer) {
  wl_display* display = wl_display_create();
  CHECK(display != nullptr);
  wlr_backend* backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
  CHECK(backend != nullptr);
  wlr_scene* scene = wlr_scene_create();
  CHECK(scene != nullptr);
  wlr_scene_output* output = wlr_scene_output_create(scene, wlr_headless_add_output(backend, 1280, 720));
  CHECK(output != nullptr);

  wlr_scene_buffer* below = wlr_scene_buffer_create(&scene->tree, nullptr);
  // A lock surface or window goes as a tree, with its buffer inside.
  wlr_scene_tree* window = wlr_scene_tree_create(&scene->tree);
  wlr_scene_buffer* shown = wlr_scene_buffer_create(window, nullptr);
  output->WLR_PRIVATE.direct_scanout_buffer = shown;

  wlr_scene_node_destroy(&below->node);
  CHECK(wlr_scene_output_direct_scanout_buffer(output) == shown);
  wlr_scene_node_destroy(&window->node);
  CHECK(wlr_scene_output_direct_scanout_buffer(output) == nullptr);

  wlr_scene_node_destroy(&scene->tree.node);
  wlr_backend_destroy(backend);
  wl_display_destroy(display);
}

int main() { return RUN_TESTS(); }
