// Timed content updates: held until their output says a frame can show them, applied by the frame that is about to be
// built, and on several outputs paced by the one most of the surface shows on.
#include "check.h"

// clang-format off
// See keybind_parse.cpp: <cmath> must precede the wayland chain.
#include <cmath> // IWYU pragma: keep
#include "wlr.h"
// clang-format on
#include "client_session.h"
#include "commit-timing-v1-client-protocol.h"
#include "scene/surface_position.h"
#include "surface/commit_timing.h"

extern "C" {
#include <wlr/interfaces/wlr_buffer.h>
}

#include <cstdint>
#include <ctime>
#include <limits>
#include <memory>

namespace {

  constexpr uint64_t kNever = std::numeric_limits<uint64_t>::max() / 2;
  constexpr uint64_t kSecond = 1'000'000'000;

  // The output answers with the time it was asked at, as it does once the frame before this one is on its way.
  constexpr uint64_t kWhenAsked = 0;

  uint64_t g_readyAtNs = kNever;

  uint64_t readyAt(const wlr_surface* /*surface*/, uint64_t /*targetNs*/, uint64_t nowNs) {
    return g_readyAtNs == kWhenAsked ? nowNs : g_readyAtNs;
  }

  uint64_t nowNs() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<uint64_t>(now.tv_sec) * kSecond + static_cast<uint64_t>(now.tv_nsec);
  }

  struct Session : ClientSession {
    std::unique_ptr<andromeda::CommitTimingManager> timing =
        std::make_unique<andromeda::CommitTimingManager>(server, readyAt);
    wp_commit_timing_manager_v1* clientTiming =
        bind<wp_commit_timing_manager_v1>(wp_commit_timing_manager_v1_interface);
  };

  void commitFor(wp_commit_timer_v1* timer, wl_surface* surface, uint64_t targetNs) {
    const uint64_t seconds = targetNs / kSecond;
    wp_commit_timer_v1_set_timestamp(
        timer, static_cast<uint32_t>(seconds >> 32U), static_cast<uint32_t>(seconds),
        static_cast<uint32_t>(targetNs % kSecond)
    );
    wl_surface_commit(surface);
  }

  constexpr wlr_buffer_impl kTestBufferImpl = {
      .destroy = [](wlr_buffer* buffer) { wlr_buffer_finish(buffer); },
      .get_dmabuf = nullptr,
      .get_shm = nullptr,
      .begin_data_ptr_access = nullptr,
      .end_data_ptr_access = nullptr,
  };

} // namespace

ANDROMEDA_TEST(theFrameThatCanShowATimedUpdateAppliesIt) {
  Session session;
  wl_surface* surface = wl_compositor_create_surface(session.clientCompositor);
  wp_commit_timer_v1* timer = wp_commit_timing_manager_v1_get_timer(session.clientTiming, surface);
  session.exchange();
  CHECK(session.surface != nullptr);

  g_readyAtNs = kNever;
  commitFor(timer, surface, nowNs() + 3600 * kSecond);
  session.exchange();
  session.timing->releaseReady();
  CHECK_EQ(session.commits, 0);

  // Its output can show it from now on, long before the time it names.
  g_readyAtNs = nowNs();
  session.timing->releaseReady();
  CHECK_EQ(session.commits, 1);

  // One whose frame is already the next applies at once.
  commitFor(timer, surface, nowNs() + 3600 * kSecond);
  session.exchange();
  CHECK_EQ(session.commits, 2);
}

ANDROMEDA_TEST(anUpdateReadyAtTheMomentItsOutputIsAskedAppliesThen) {
  Session session;
  wl_surface* surface = wl_compositor_create_surface(session.clientCompositor);
  wp_commit_timer_v1* timer = wp_commit_timing_manager_v1_get_timer(session.clientTiming, surface);
  g_readyAtNs = kNever;
  commitFor(timer, surface, nowNs() + 3600 * kSecond);
  session.exchange();
  CHECK_EQ(session.commits, 0);

  g_readyAtNs = kWhenAsked;
  session.timing->releaseReady();
  CHECK_EQ(session.commits, 1);
  commitFor(timer, surface, nowNs() + 3600 * kSecond);
  session.exchange();
  CHECK_EQ(session.commits, 2);
}

ANDROMEDA_TEST(anUpdateHeldPastItsTimerObjectStillShows) {
  Session session;
  wl_surface* surface = wl_compositor_create_surface(session.clientCompositor);
  wp_commit_timer_v1* timer = wp_commit_timing_manager_v1_get_timer(session.clientTiming, surface);
  g_readyAtNs = kNever;
  commitFor(timer, surface, nowNs() + 3600 * kSecond);
  wp_commit_timer_v1_destroy(timer);
  session.exchange();
  CHECK_EQ(session.commits, 0);
  g_readyAtNs = nowNs();
  session.timing->releaseReady();
  CHECK_EQ(session.commits, 1);
}

ANDROMEDA_TEST(theOutputMostOfASurfaceShowsOnPacesIt) {
  Session session;
  wl_compositor_create_surface(session.clientCompositor);
  session.exchange();
  CHECK(session.surface != nullptr);

  wlr_backend* backend = wlr_headless_backend_create(wl_display_get_event_loop(session.server));
  wlr_output* left = addEnabledOutput(backend);
  wlr_output* right = addEnabledOutput(backend);
  wlr_scene* scene = wlr_scene_create();
  wlr_scene_output_create(scene, left);
  wlr_scene_output_set_position(wlr_scene_output_create(scene, right), 640, 0);

  wlr_scene_surface* shown = wlr_scene_surface_create(&scene->tree, session.surface);
  wlr_buffer content{};
  wlr_buffer_init(&content, &kTestBufferImpl, 300, 200);
  CHECK(andromeda::surfacePacingOutput(scene, session.surface) == nullptr);
  wlr_scene_buffer_set_buffer(shown->buffer, &content);
  wlr_scene_node_set_position(&shown->buffer->node, 600, 0);
  CHECK(andromeda::surfacePacingOutput(scene, session.surface) == right);
  wlr_scene_node_set_position(&shown->buffer->node, 400, 0);
  CHECK(andromeda::surfacePacingOutput(scene, session.surface) == left);

  wlr_scene_node_destroy(&scene->tree.node);
  wlr_buffer_drop(&content);
  wlr_backend_destroy(backend);
}

int main() { return RUN_TESTS(); }
