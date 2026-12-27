#include "server/syncobj_unmap_release.h"

#include "wlr.h"

#include <cstdint>

namespace andromeda {

  namespace {

    struct SurfaceWatch {
      wlr_surface* surface = nullptr;
      // The buffer applied last and its release point; `buffer` is null once the compositor has dropped it.
      wlr_buffer* buffer = nullptr;
      wlr_drm_syncobj_timeline* timeline = nullptr;
      uint64_t point = 0;
      // A NULL buffer has replaced it since, so nothing but this watch signals the point.
      bool unmapped = false;
      wl_listener commit{};
      wl_listener destroy{};
      wl_listener bufferDestroy{};

      void dropBuffer() {
        if (buffer != nullptr) {
          wl_list_remove(&bufferDestroy.link);
          buffer = nullptr;
        }
      }

      void forget() {
        dropBuffer();
        wlr_drm_syncobj_timeline_unref(timeline);
        timeline = nullptr;
        unmapped = false;
      }

      void signalIfDone() {
        if (timeline != nullptr && unmapped && buffer == nullptr) {
          wlr_drm_syncobj_timeline_signal(timeline, point);
          forget();
        }
      }
    };

    // A surface's client buffer goes with its last lock: the surface's own, a closing animation's or a capture's.
    void onBufferDestroy(wl_listener* listener, void* /*data*/) {
      SurfaceWatch* watch;
      watch = wl_container_of(listener, watch, bufferDestroy);
      watch->dropBuffer();
      watch->signalIfDone();
    }

    // Looks at commits as they apply, not as the client sends them: a buffer that waits for its fence is still behind
    // the one on screen when the client attaches NULL.
    void onCommit(wl_listener* listener, void* /*data*/) {
      SurfaceWatch* watch;
      watch = wl_container_of(listener, watch, commit);
      wlr_surface* surface = watch->surface;
      if ((surface->current.committed & WLR_SURFACE_STATE_BUFFER) == 0) {
        return;
      }
      if (surface->buffer == nullptr) {
        watch->unmapped = true;
        watch->signalIfDone();
        return;
      }
      // A new buffer replaces the synced state, and wlroots signals the previous release point itself.
      watch->forget();
      wlr_drm_syncobj_timeline* timeline = andromedafx_linux_drm_syncobj_release_point(surface, &watch->point);
      if (timeline == nullptr) {
        return;
      }
      watch->timeline = wlr_drm_syncobj_timeline_ref(timeline);
      watch->buffer = &surface->buffer->base;
      watch->bufferDestroy.notify = onBufferDestroy;
      wl_signal_add(&watch->buffer->events.destroy, &watch->bufferDestroy);
    }

    void onSurfaceDestroy(wl_listener* listener, void* /*data*/) {
      SurfaceWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      // Destroying the surface finishes the synced state, which signals the pending point.
      watch->forget();
      wl_list_remove(&watch->commit.link);
      wl_list_remove(&watch->destroy.link);
      delete watch;
    }

  } // namespace

  SyncobjUnmapRelease::SyncobjUnmapRelease(wlr_compositor* compositor) {
    m_newSurface.notify = onNewSurface;
    wl_signal_add(&compositor->events.new_surface, &m_newSurface);
  }

  SyncobjUnmapRelease::~SyncobjUnmapRelease() { wl_list_remove(&m_newSurface.link); }

  void SyncobjUnmapRelease::onNewSurface(wl_listener* /*listener*/, void* data) {
    auto* watch = new SurfaceWatch();
    watch->surface = static_cast<wlr_surface*>(data);
    watch->commit.notify = onCommit;
    wl_signal_add(&watch->surface->events.commit, &watch->commit);
    watch->destroy.notify = onSurfaceDestroy;
    wl_signal_add(&watch->surface->events.destroy, &watch->destroy);
  }

} // namespace andromeda
