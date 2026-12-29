#pragma once

#include "wlr.h"

namespace andromeda {

  class View;
  class ToplevelThumbnailManager;

  // One live source from andromeda_toplevel_thumbnail_manager_v1: a scene capture of its window's capture tree, bounded
  // to the client's size. It is freed once the client has destroyed its object and no capture session uses it, or
  // when the capture tree ends.
  struct ToplevelThumbnailSource {
    // Null once the manager is gone (compositor teardown).
    ToplevelThumbnailManager* manager = nullptr;
    // Null once the window has dropped it (role destroyed or window freed).
    View* view = nullptr;
    wlr_ext_image_capture_source_v1* source = nullptr;
    // Null once the client has destroyed the source object.
    wl_resource* resource = nullptr;
    wl_listener sourceDestroy{};
    wl_listener resourceDestroy{};
  };

} // namespace andromeda
