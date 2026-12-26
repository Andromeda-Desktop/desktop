#pragma once

// One xdg toplevel of an in-process client on a wlroots compositor with a software renderer: no backend, and no socket
// in the runtime directory. A test can hold the client's next commit the way a fence or a fifo barrier does.

// clang-format off
// See keybind_parse.cpp: <cmath> must precede the wayland chain.
#include <cmath> // IWYU pragma: keep
#include "wlr.h"
// clang-format on

extern "C" {
#include <wlr/render/pixman.h>
}

#include "xdg-shell-client-protocol.h"

#include <cstring>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client.h>

namespace andromeda::test {

  struct Server {
    wl_display* display = wl_display_create();
    wlr_renderer* renderer = wlr_pixman_renderer_create();
    wlr_surface* surface = nullptr;
    // Holds the next commit the client sends, until release().
    bool hold = false;

    Server() {
      wlr_renderer_init_wl_shm(renderer, display);
      wlr_compositor_create(display, 6, renderer);
      wlr_xdg_shell* shell = wlr_xdg_shell_create(display, 6);
      m_newToplevel.notify = [](wl_listener* listener, void* data) {
        Server* self;
        self = wl_container_of(listener, self, m_newToplevel);
        self->surface = static_cast<wlr_xdg_toplevel*>(data)->base->surface;
        wl_signal_add(&self->surface->events.client_commit, &self->m_clientCommit);
        wl_signal_add(&self->surface->events.commit, &self->m_commit);
        wl_signal_add(&self->surface->events.destroy, &self->m_destroy);
      };
      wl_signal_add(&shell->events.new_toplevel, &m_newToplevel);
      m_clientCommit.notify = [](wl_listener* listener, void* /*data*/) {
        Server* self;
        self = wl_container_of(listener, self, m_clientCommit);
        if (self->hold) {
          self->hold = false;
          self->m_heldSeq = wlr_surface_lock_pending(self->surface);
        }
      };
      m_commit.notify = [](wl_listener* listener, void* /*data*/) {
        Server* self;
        self = wl_container_of(listener, self, m_commit);
        wlr_xdg_surface* xdg = wlr_xdg_surface_try_from_wlr_surface(self->surface);
        if (xdg->initial_commit) {
          wlr_xdg_surface_schedule_configure(xdg);
        }
      };
      m_destroy.notify = [](wl_listener* listener, void* /*data*/) {
        Server* self;
        self = wl_container_of(listener, self, m_destroy);
        wl_list_remove(&self->m_clientCommit.link);
        wl_list_remove(&self->m_commit.link);
        wl_list_remove(&self->m_destroy.link);
        self->surface = nullptr;
      };
    }
    ~Server() {
      wl_list_remove(&m_newToplevel.link);
      wl_display_destroy_clients(display);
      wlr_renderer_destroy(renderer);
      wl_display_destroy(display);
    }
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    void release() { wlr_surface_unlock_cached(surface, m_heldSeq); }

  private:
    uint32_t m_heldSeq = 0;
    wl_listener m_newToplevel{};
    wl_listener m_clientCommit{};
    wl_listener m_commit{};
    wl_listener m_destroy{};
  };

  struct Client {
    Server& server;
    wl_display* display = nullptr;
    wl_registry* registry = nullptr;
    wl_compositor* compositor = nullptr;
    wl_shm* shm = nullptr;
    xdg_wm_base* wmBase = nullptr;
    wl_surface* surface = nullptr;
    int configures = 0;

    // `listener`: for a test that needs more globals than these; it passes each one on to bind().
    explicit Client(Server& owner, const wl_registry_listener* listener = &kRegistryListener) : server(owner) {
      int sockets[2];
      if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) {
        return;
      }
      wl_client_create(server.display, sockets[0]);
      display = wl_display_connect_to_fd(sockets[1]);
      registry = wl_display_get_registry(display);
      wl_registry_add_listener(registry, listener, this);
      exchange();
      surface = wl_compositor_create_surface(compositor);
      xdg_surface* xdgSurface = xdg_wm_base_get_xdg_surface(wmBase, surface);
      xdg_surface_add_listener(xdgSurface, &kSurfaceListener, this);
      xdg_toplevel_add_listener(xdg_surface_get_toplevel(xdgSurface), &kToplevelListener, this);
    }
    ~Client() { wl_display_disconnect(display); }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    static void bind(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t /*version*/) {
      auto* self = static_cast<Client*>(data);
      if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
        self->compositor = static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 4));
      } else if (std::strcmp(interface, wl_shm_interface.name) == 0) {
        self->shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
      } else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0) {
        self->wmBase = static_cast<xdg_wm_base*>(wl_registry_bind(registry, name, &xdg_wm_base_interface, 1));
      }
    }

    // A buffer of size x size pixels; the client's connection keeps it.
    [[nodiscard]] wl_buffer* buffer(int size) const {
      const int fd = memfd_create("surface-client", MFD_CLOEXEC);
      wl_buffer* created = nullptr;
      if (ftruncate(fd, static_cast<off_t>(size) * size * 4) == 0) {
        wl_shm_pool* pool = wl_shm_create_pool(shm, fd, size * size * 4);
        created = wl_shm_pool_create_buffer(pool, 0, size, size, size * 4, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
      }
      close(fd);
      return created;
    }

    void commit() const { wl_surface_commit(surface); }
    void commit(wl_buffer* attached) const {
      wl_surface_attach(surface, attached, 0, 0);
      commit();
    }
    // Commits without a buffer, takes the configure and shows a first buffer.
    void map(wl_buffer* first) const {
      commit();
      exchange();
      commit(first);
      exchange();
    }

    // Passes requests and events both ways until neither side has more to say.
    void exchange() const {
      for (int round = 0; round < 8; ++round) {
        wl_display_flush(display);
        wl_event_loop_dispatch(wl_display_get_event_loop(server.display), 0);
        wl_display_flush_clients(server.display);
        while (wl_display_prepare_read(display) != 0) {
          wl_display_dispatch_pending(display);
        }
        pollfd ready{.fd = wl_display_get_fd(display), .events = POLLIN, .revents = 0};
        if (poll(&ready, 1, 0) > 0) {
          wl_display_read_events(display);
        } else {
          wl_display_cancel_read(display);
        }
        wl_display_dispatch_pending(display);
      }
    }

    static constexpr wl_registry_listener kRegistryListener = {
        .global = bind,
        .global_remove = [](void*, wl_registry*, uint32_t) {},
    };

  private:
    static constexpr xdg_surface_listener kSurfaceListener = {
        .configure = [](void* data, xdg_surface* xdgSurface, uint32_t serial) {
          ++static_cast<Client*>(data)->configures;
          xdg_surface_ack_configure(xdgSurface, serial);
        },
    };
    static constexpr xdg_toplevel_listener kToplevelListener = {
        .configure = [](void*, xdg_toplevel*, int32_t, int32_t, wl_array*) {},
        .close = [](void*, xdg_toplevel*) {},
        .configure_bounds = [](void*, xdg_toplevel*, int32_t, int32_t) {},
        .wm_capabilities = [](void*, xdg_toplevel*, wl_array*) {},
    };
  };

} // namespace andromeda::test
