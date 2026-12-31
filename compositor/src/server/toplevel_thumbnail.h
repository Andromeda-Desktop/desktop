#pragma once

#include "view/thumbnail_source.h"
#include "wlr.h"

#include <vector>

namespace andromeda {

  struct PolicyContext;

  // Serves andromeda_toplevel_thumbnail_manager_v1: a window capture source whose buffers fit a client-given size, so
  // a thumbnail is rendered and read back at thumbnail size instead of at the window's full pixel size.
  class ToplevelThumbnailManager {
  public:
    explicit ToplevelThumbnailManager(const PolicyContext& context);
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
    const PolicyContext& m_context;
    wl_global* m_global = nullptr;
    wl_event_source* m_releaseIdle = nullptr;
    std::vector<ToplevelThumbnailSource*> m_sources;
  };

} // namespace andromeda
