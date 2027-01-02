#pragma once

#include <vector>

struct wlr_buffer;
struct wlr_scene_buffer;
struct wlr_scene_tree;
struct wlr_surface;

namespace andromeda {

  class DskSurfaceManager;

  // A picture of the buffers `from` shows, at their places from its origin, as children of `into`. It takes no input,
  // and a copy of a secure surface stays secure.
  // Each copied client buffer stays the compositor's until its last copy is gone (holdReleaseForCopy).
  std::vector<wlr_scene_buffer*> copyShownBuffers(wlr_scene_tree* from, wlr_scene_tree* into, DskSurfaceManager* dsk);

  // Every scene copy of `buffer`, which `surface` shows, calls this: an explicitly synchronized client gets its release
  // point from the frames that draw the surface itself, and would draw into a buffer that a copy still shows.
  void holdReleaseForCopy(wlr_surface* surface, wlr_buffer* buffer);

} // namespace andromeda
