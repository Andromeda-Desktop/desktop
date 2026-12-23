#pragma once

#include <vector>

struct wlr_scene_buffer;
struct wlr_scene_tree;

namespace andromeda {

  class DskSurfaceManager;

  // A picture of the buffers `from` shows, at their places from its origin, as children of `into`. It takes no input,
  // and a copy of a secure surface stays secure.
  std::vector<wlr_scene_buffer*> copyShownBuffers(wlr_scene_tree* from, wlr_scene_tree* into, DskSurfaceManager* dsk);

} // namespace andromeda
