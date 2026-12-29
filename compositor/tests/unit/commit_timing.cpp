// Timed content updates: held until their output says a frame can show them, applied by the frame that is about to be
// built, and on several outputs paced by the one most of the surface shows on.
#include "check.h"

// clang-format off
// See keybind_parse.cpp: <cmath> must precede the wayland chain.
#include <cmath> // IWYU pragma: keep
#include "wlr.h"
// clang-format on
#include "commit-timing-v1-client-protocol.h"
#include "scene/surface_position.h"
#include "surface/commit_timing.h"

extern "C" {
#include <wlr/backend/headless.h>
#include <wlr/interfaces/wlr_buffer.h>
}

#include <array>
#include <cstdint>
#include <ctime>
#include <limits>
#include <string_view>
#include <sys/socket.h>
#include <wayland-client.h>

namespace {

  constexpr uint64_t kNever = std::numeric_limits<uint64_t>::max() / 2;
  constexpr uint64_t kSecond = 1'000'000'000;

  uint64_t g_readyAtNs = kNever;

  uint64_t readyAt(const wlr_surface* /*surface*/, uint64_t /*targetNs*/) { return g_readyAtNs; }

  uint64_t nowNs() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<uint64_t>(now.tv_sec) * kSecond + static_cast<uint64_t>(now.tv_nsec);
  }

  // One client and the server it talks to, in one thread.
  struct Session {
    wl_display* server = wl_display_create();
    wlr_compositor* compositor = wlr_compositor_create(server, 6, nullptr);
    andromeda::CommitTimingManager* timing = new andromeda::CommitTimingManager(server, readyAt);
    wl_display* client = nullptr;
    wl_compositor* clientCompositor = nullptr;
    wp_commit_timing_manager_v1* clientTiming = nullptr;
    wlr_surface* surface = nullptr;
    int commits = 0;
    wl_listener newSurface{};
    wl_listener commit{};

    Session() {
      std::array<int, 2> pair{};
      CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair.data()) == 0);
      CHECK(wl_client_create(server, pair[0]) != nullptr);
      client = wl_display_connect_to_fd(pair[1]);
      newSurface.notify = [](wl_listener* listener, void* data) {
        Session* self = wl_container_of(listener, self, newSurface);
        self->surface = static_cast<wlr_surface*>(data);
        wl_signal_add(&self->surface->events.commit, &self->commit);
      };
      wl_signal_add(&compositor->events.new_surface, &newSurface);
      commit.notify = [](wl_listener* listener, void* /*data*/) {
        Session* self = wl_container_of(listener, self, commit);
        ++self->commits;
      };
      static constexpr wl_registry_listener kRegistry = {
          .global =
              [](void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t /*version*/) {
                auto* self = static_cast<Session*>(data);
                if (std::string_view(interface) == wl_compositor_interface.name) {
                  self->clientCompositor =
                      static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 6));
                } else if (std::string_view(interface) == wp_commit_timing_manager_v1_interface.name) {
                  self->clientTiming = static_cast<wp_commit_timing_manager_v1*>(
                      wl_registry_bind(registry, name, &wp_commit_timing_manager_v1_interface, 1)
                  );
                }
              },
          .global_remove = [](void* /*data*/, wl_registry* /*registry*/, uint32_t /*name*/) {},
      };
      wl_registry_add_listener(wl_display_get_registry(client), &kRegistry, this);
      exchange();
      exchange();
    }

    ~Session() {
      wl_list_remove(&newSurface.link);
      if (surface != nullptr) {
        wl_list_remove(&commit.link);
      }
      wl_display_disconnect(client);
      delete timing;
      wl_display_destroy_clients(server);
      wl_display_destroy(server);
    }

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    // Requests to the server, its events back.
    void exchange() {
      wl_display_flush(client);
      wl_event_loop_dispatch(wl_display_get_event_loop(server), 0);
      wl_display_flush_clients(server);
      if (wl_display_prepare_read(client) == 0) {
        wl_display_read_events(client);
      }
      wl_display_dispatch_pending(client);
    }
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
  wlr_output* left = wlr_headless_add_output(backend, 640, 480);
  wlr_output* right = wlr_headless_add_output(backend, 640, 480);
  CHECK(left != nullptr && right != nullptr);
  for (wlr_output* output : {left, right}) {
    wlr_output_state state{};
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, true);
    CHECK(wlr_output_commit_state(output, &state));
    wlr_output_state_finish(&state);
  }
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
