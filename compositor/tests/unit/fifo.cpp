// Updates that wait on a barrier are let go of one latch at a time, also when wlroots applies several commits as one or
// applies commits from before the fifo object existed.
#include "check.h"

// clang-format off
// See keybind_parse.cpp: <cmath> must precede the wayland chain.
#include <cmath> // IWYU pragma: keep
#include "wlr.h"
// clang-format on
#include "client_session.h"
#include "fifo-v1-client-protocol.h"
#include "surface/fifo.h"

#include <cstdint>
#include <memory>

namespace {

  struct Session : ClientSession {
    std::unique_ptr<andromeda::FifoManager> fifo =
        std::make_unique<andromeda::FifoManager>(server, [](wlr_output* /*output*/) {});
    wp_fifo_manager_v1* clientFifo = bind<wp_fifo_manager_v1>(wp_fifo_manager_v1_interface);
    wlr_backend* backend = wlr_headless_backend_create(wl_display_get_event_loop(server));
    wlr_output* output = addEnabledOutput(backend);
    wl_surface* clientSurface = wl_compositor_create_surface(clientCompositor);

    Session() {
      exchange();
      CHECK(surface != nullptr);
      wlr_surface_send_enter(surface, output);
    }

    ~Session() { wlr_backend_destroy(backend); }

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    void commitPlain() {
      wl_surface_commit(clientSurface);
      exchange();
    }

    void commitBehindBarrier(wp_fifo_v1* object) {
      wp_fifo_v1_set_barrier(object);
      wp_fifo_v1_wait_barrier(object);
      commitPlain();
    }
  };

} // namespace

ANDROMEDA_TEST(aCommitMergedIntoAWaitingOneDoesNotStopTheQueue) {
  Session session;
  wp_fifo_v1* object = wp_fifo_manager_v1_get_fifo(session.clientFifo, session.clientSurface);
  session.commitBehindBarrier(object);
  CHECK_EQ(session.commits, 1);

  session.commitBehindBarrier(object);
  // Behind the waiting head and held by nobody, so the next commit is merged into it.
  session.commitPlain();
  session.commitBehindBarrier(object);
  session.commitBehindBarrier(object);
  CHECK_EQ(session.commits, 1);

  session.fifo->latched(session.output);
  CHECK_EQ(session.commits, 2);
  session.fifo->latched(session.output);
  CHECK_EQ(session.commits, 3);
  session.fifo->latched(session.output);
  CHECK_EQ(session.commits, 4);
}

ANDROMEDA_TEST(commitsFromBeforeTheFifoObjectDoNotStandForItsOwn) {
  Session session;
  wp_fifo_v1* first = wp_fifo_manager_v1_get_fifo(session.clientFifo, session.clientSurface);
  session.exchange();
  const uint32_t firstLock = wlr_surface_lock_pending(session.surface);
  session.commitPlain();
  const uint32_t secondLock = wlr_surface_lock_pending(session.surface);
  session.commitPlain();
  wp_fifo_v1_destroy(first);

  wp_fifo_v1* second = wp_fifo_manager_v1_get_fifo(session.clientFifo, session.clientSurface);
  session.commitBehindBarrier(second);
  session.commitBehindBarrier(second);
  session.commitBehindBarrier(second);
  CHECK_EQ(session.commits, 0);

  wlr_surface_unlock_cached(session.surface, firstLock);
  CHECK_EQ(session.commits, 1);
  wlr_surface_unlock_cached(session.surface, secondLock);
  CHECK_EQ(session.commits, 3);
  session.fifo->latched(session.output);
  CHECK_EQ(session.commits, 4);
}

ANDROMEDA_TEST(aBarrierStillQueuedOutlivesItsFifoObject) {
  Session session;
  wp_fifo_v1* first = wp_fifo_manager_v1_get_fifo(session.clientFifo, session.clientSurface);
  session.exchange();
  const uint32_t lock = wlr_surface_lock_pending(session.surface);
  session.commitBehindBarrier(first);
  wp_fifo_v1_destroy(first);
  wp_fifo_v1* second = wp_fifo_manager_v1_get_fifo(session.clientFifo, session.clientSurface);
  session.commitBehindBarrier(second);

  wlr_surface_unlock_cached(session.surface, lock);
  CHECK_EQ(session.commits, 1);
  session.fifo->latched(session.output);
  CHECK_EQ(session.commits, 2);
}

ANDROMEDA_TEST(aWindowThatLeavesTheScreenWaitsForNothing) {
  Session session;
  wlr_output* other = addEnabledOutput(session.backend);
  wp_fifo_v1* object = wp_fifo_manager_v1_get_fifo(session.clientFifo, session.clientSurface);
  for (int i = 0; i < 4; ++i) {
    session.commitBehindBarrier(object);
  }
  CHECK_EQ(session.commits, 1);

  wlr_surface_send_leave(session.surface, session.output);
  session.fifo->latched(other);
  CHECK_EQ(session.commits, 4);
}

ANDROMEDA_TEST(aWindowOnAScreenThatGoesOffWaitsForNothing) {
  Session session;
  wp_fifo_v1* object = wp_fifo_manager_v1_get_fifo(session.clientFifo, session.clientSurface);
  for (int i = 0; i < 4; ++i) {
    session.commitBehindBarrier(object);
  }
  CHECK_EQ(session.commits, 1);

  wlr_output_state state{};
  wlr_output_state_init(&state);
  wlr_output_state_set_enabled(&state, false);
  CHECK(wlr_output_commit_state(session.output, &state));
  wlr_output_state_finish(&state);
  session.fifo->outputGone();
  session.exchange();
  CHECK_EQ(session.commits, 4);
}

int main() { return RUN_TESTS(); }
