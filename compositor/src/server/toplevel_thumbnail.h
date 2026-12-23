#pragma once

#include "wlr.h"

#include <vector>

namespace andromeda {

  class Server;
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

  // Serves andromeda_toplevel_thumbnail_manager_v1: a window capture source whose buffers fit a client-given size, so
  // a thumbnail is rendered and read back at thumbnail size instead of at the window's full pixel size.
  class ToplevelThumbnailManager {
  public:
    explicit ToplevelThumbnailManager(Server& server);
    ~ToplevelThumbnailManager();
    ToplevelThumbnailManager(const ToplevelThumbnailManager&) = delete;
    ToplevelThumbnailManager& operator=(const ToplevelThumbnailManager&) = delete;

    // A capture session on `source` has ended; the source is freed once it was the last one and the client has
    // destroyed the source object.
    void sessionEnded(const wlr_ext_image_capture_source_v1* source);
    // Moves every source to a new allocator and renderer; one that cannot move ends.
    void rendererChanged(wlr_allocator* allocator, wlr_renderer* renderer);

  private:
    friend struct ToplevelThumbnailCallbacks;
    // Runs from an idle: a session's destroy signal is followed by wlroots' stop call on its source.
    void scheduleRelease();
    static void releaseUnused(void* data);
    Server& m_server;
    wl_global* m_global = nullptr;
    wl_event_source* m_releaseIdle = nullptr;
    std::vector<ToplevelThumbnailSource*> m_sources;
  };

} // namespace andromeda
