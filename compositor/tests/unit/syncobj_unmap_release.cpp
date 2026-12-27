// A client that hides a window waits for the release point of the last frame it sent before it draws again. wlroots
// never signals that point, so SyncobjUnmapRelease does, whatever the frame still waited for.
#include "check.h"

// clang-format off
// See keybind_parse.cpp: <cmath> must precede the wayland chain.
#include <cmath> // IWYU pragma: keep
#include "server/syncobj_unmap_release.h"
#include "wlr.h"
// clang-format on

extern "C" {
#include <wlr/interfaces/wlr_buffer.h>
}

#include <vector>

namespace {

  // The surface's current release point, as wlroots keeps it: a commit without a buffer leaves it.
  uint64_t currentPoint = 0;
  std::vector<uint64_t> signalled;
  auto* const kTimeline = reinterpret_cast<wlr_drm_syncobj_timeline*>(&currentPoint);

} // namespace

extern "C" {
wlr_drm_syncobj_timeline* __wrap_andromedafx_linux_drm_syncobj_release_point(wlr_surface* /*surface*/, uint64_t* point) {
  *point = currentPoint;
  return kTimeline;
}
wlr_drm_syncobj_timeline* __wrap_wlr_drm_syncobj_timeline_ref(wlr_drm_syncobj_timeline* timeline) { return timeline; }
void __wrap_wlr_drm_syncobj_timeline_unref(wlr_drm_syncobj_timeline* /*timeline*/) {}
bool __wrap_wlr_drm_syncobj_timeline_signal(wlr_drm_syncobj_timeline* /*timeline*/, uint64_t point) {
  signalled.push_back(point);
  return true;
}
}

namespace {

  const wlr_buffer_impl kBufferImpl = {
      .destroy =
          [](wlr_buffer* buffer) {
            wlr_buffer_finish(buffer);
            wlr_client_buffer* client;
            client = wl_container_of(buffer, client, base);
            delete client;
          },
      .get_dmabuf = nullptr,
      .get_shm = nullptr,
      .begin_data_ptr_access = nullptr,
      .end_data_ptr_access = nullptr,
  };

  // Hand-built: only what SyncobjUnmapRelease reads. A commit reaches it once when the client sends it and once when it
  // applies, which is later for one that waits for its fence.
  struct Surface {
    wlr_compositor compositor{};
    wlr_surface surface{};
    andromeda::SyncobjUnmapRelease* release = nullptr;

    Surface() {
      signalled.clear();
      wl_signal_init(&compositor.events.new_surface);
      wl_signal_init(&surface.events.client_commit);
      wl_signal_init(&surface.events.commit);
      wl_signal_init(&surface.events.destroy);
      release = new andromeda::SyncobjUnmapRelease(&compositor);
      wl_signal_emit_mutable(&compositor.events.new_surface, &surface);
    }
    ~Surface() {
      wl_signal_emit_mutable(&surface.events.destroy, &surface);
      delete release;
      if (surface.buffer != nullptr) {
        wlr_buffer_unlock(&surface.buffer->base);
      }
    }
    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;

    void send(bool buffer) {
      static wlr_buffer attached{};
      surface.pending.committed = WLR_SURFACE_STATE_BUFFER;
      surface.pending.buffer = buffer ? &attached : nullptr;
      wl_signal_emit_mutable(&surface.events.client_commit, nullptr);
    }
    // point 0: a NULL buffer.
    void apply(uint64_t point) {
      if (surface.buffer != nullptr) {
        wlr_buffer_unlock(&surface.buffer->base);
        surface.buffer = nullptr;
      }
      if (point != 0) {
        currentPoint = point;
        surface.buffer = new wlr_client_buffer{};
        wlr_buffer_init(&surface.buffer->base, &kBufferImpl, 1, 1);
        wlr_buffer_lock(&surface.buffer->base);
        wlr_buffer_drop(&surface.buffer->base);
      }
      surface.current.committed = WLR_SURFACE_STATE_BUFFER;
      wl_signal_emit_mutable(&surface.events.commit, &surface);
    }
    void commit(uint64_t point) {
      send(point != 0);
      apply(point);
    }
  };

  using Points = std::vector<uint64_t>;

} // namespace

ANDROMEDA_TEST(aHiddenSurfaceReleasesItsLastBuffer) {
  Surface surface;
  surface.commit(1);
  CHECK(signalled.empty());
  surface.commit(0);
  CHECK(signalled == Points{1});
}

ANDROMEDA_TEST(aBufferSomeoneStillShowsIsReleasedOnceTheyAreDone) {
  Surface surface;
  surface.commit(1);
  wlr_buffer* shown = wlr_buffer_lock(&surface.surface.buffer->base);
  surface.commit(0);
  CHECK(signalled.empty());
  wlr_buffer_unlock(shown);
  CHECK(signalled == Points{1});
}

ANDROMEDA_TEST(aSecondNullBufferKeepsTheRelease) {
  Surface surface;
  surface.commit(1);
  wlr_buffer* shown = wlr_buffer_lock(&surface.surface.buffer->base);
  surface.commit(0);
  surface.commit(0);
  wlr_buffer_unlock(shown);
  CHECK(signalled == Points{1});
}

ANDROMEDA_TEST(aFrameThatStillWaitedWhenTheClientHidIsReleased) {
  Surface surface;
  surface.commit(1);
  // Frame 2 waits for its fence, the NULL buffer behind it.
  surface.send(true);
  surface.send(false);
  surface.apply(2);
  surface.apply(0);
  CHECK(!signalled.empty() && signalled.back() == 2);
}

ANDROMEDA_TEST(aNewBufferLeavesTheReleaseToWlroots) {
  Surface surface;
  surface.commit(1);
  wlr_buffer* shown = wlr_buffer_lock(&surface.surface.buffer->base);
  surface.commit(0);
  surface.commit(2);
  wlr_buffer_unlock(shown);
  CHECK(signalled.empty());
}

int main() { return RUN_TESTS(); }
