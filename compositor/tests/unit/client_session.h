#pragma once

// One client and the server it talks to, in one thread. Include after "wlr.h".

#include "check.h"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <sys/socket.h>
#include <utility>
#include <wayland-client.h>

extern "C" {
#include <wlr/backend/headless.h>
}

struct ClientSession {
  wl_display* server = wl_display_create();
  wlr_compositor* compositor = wlr_compositor_create(server, 6, nullptr);
  wl_display* client = nullptr;
  wl_registry* registry = nullptr;
  wl_compositor* clientCompositor = nullptr;
  // The first surface the client creates, and how many content updates were applied to it.
  wlr_surface* surface = nullptr;
  int commits = 0;
  std::map<std::string, std::pair<uint32_t, uint32_t>> globals;
  wl_listener newSurface{};
  wl_listener commit{};

  ClientSession() {
    std::array<int, 2> pair{};
    CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair.data()) == 0);
    CHECK(wl_client_create(server, pair[0]) != nullptr);
    client = wl_display_connect_to_fd(pair[1]);
    newSurface.notify = [](wl_listener* listener, void* data) {
      ClientSession* self = wl_container_of(listener, self, newSurface);
      if (self->surface == nullptr) {
        self->surface = static_cast<wlr_surface*>(data);
        wl_signal_add(&self->surface->events.commit, &self->commit);
      }
    };
    wl_signal_add(&compositor->events.new_surface, &newSurface);
    commit.notify = [](wl_listener* listener, void* /*data*/) {
      ClientSession* self = wl_container_of(listener, self, commit);
      ++self->commits;
    };
    static constexpr wl_registry_listener kRegistry = {
        .global =
            [](void* data, wl_registry* /*registry*/, uint32_t name, const char* interface, uint32_t version) {
              static_cast<ClientSession*>(data)->globals[interface] = {name, version};
            },
        .global_remove = [](void* /*data*/, wl_registry* /*registry*/, uint32_t /*name*/) {},
    };
    registry = wl_display_get_registry(client);
    wl_registry_add_listener(registry, &kRegistry, this);
    clientCompositor = bind<wl_compositor>(wl_compositor_interface);
  }

  ~ClientSession() {
    wl_list_remove(&newSurface.link);
    if (surface != nullptr) {
      wl_list_remove(&commit.link);
    }
    wl_display_disconnect(client);
    wl_display_destroy_clients(server);
    wl_display_destroy(server);
  }

  ClientSession(const ClientSession&) = delete;
  ClientSession& operator=(const ClientSession&) = delete;

  template <typename Proxy> Proxy* bind(const wl_interface& interface) {
    exchange();
    const auto found = globals.find(interface.name);
    CHECK(found != globals.end());
    const auto [name, version] = found->second;
    auto* proxy = static_cast<Proxy*>(wl_registry_bind(registry, name, &interface, version));
    exchange();
    return proxy;
  }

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

inline wlr_output* addEnabledOutput(wlr_backend* backend) {
  wlr_output* output = wlr_headless_add_output(backend, 640, 480);
  CHECK(output != nullptr);
  wlr_output_state state{};
  wlr_output_state_init(&state);
  wlr_output_state_set_enabled(&state, true);
  CHECK(wlr_output_commit_state(output, &state));
  wlr_output_state_finish(&state);
  return output;
}
