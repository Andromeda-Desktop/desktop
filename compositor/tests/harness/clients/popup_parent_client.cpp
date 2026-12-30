// Names, as the parent of a popup, a surface whose popup was never placed or is gone, or takes a window away from under
// its popup. Prints "done" once the compositor has answered every step.
#include "xdg-shell-client-protocol.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <print>
#include <wayland-client.h>

namespace {

  struct Globals {
    wl_compositor* compositor = nullptr;
    xdg_wm_base* wmBase = nullptr;
  };

  struct Role {
    wl_surface* surface = nullptr;
    xdg_surface* xdgSurface = nullptr;
  };

  void surfaceConfigure(void*, xdg_surface* surface, uint32_t serial) { xdg_surface_ack_configure(surface, serial); }

  constexpr xdg_surface_listener kSurfaceListener = {.configure = surfaceConfigure};

  void popupConfigure(void*, xdg_popup*, int32_t, int32_t, int32_t, int32_t) {}
  void popupDone(void*, xdg_popup*) { std::println("popup-done"); }
  void popupRepositioned(void*, xdg_popup*, uint32_t) {}

  constexpr xdg_popup_listener kPopupListener = {
      .configure = popupConfigure,
      .popup_done = popupDone,
      .repositioned = popupRepositioned,
  };

  void wmBasePing(void*, xdg_wm_base* wmBase, uint32_t serial) { xdg_wm_base_pong(wmBase, serial); }

  constexpr xdg_wm_base_listener kWmBaseListener = {.ping = wmBasePing};

  void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t) {
    auto& globals = *static_cast<Globals*>(data);
    if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
      globals.compositor = static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 4));
    } else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0) {
      globals.wmBase = static_cast<xdg_wm_base*>(wl_registry_bind(registry, name, &xdg_wm_base_interface, 3));
      xdg_wm_base_add_listener(globals.wmBase, &kWmBaseListener, nullptr);
    }
  }

  void registryGlobalRemove(void*, wl_registry*, uint32_t) {}

  constexpr wl_registry_listener kRegistryListener = {
      .global = registryGlobal,
      .global_remove = registryGlobalRemove,
  };

  Role createRole(const Globals& globals) {
    Role role;
    role.surface = wl_compositor_create_surface(globals.compositor);
    role.xdgSurface = xdg_wm_base_get_xdg_surface(globals.wmBase, role.surface);
    xdg_surface_add_listener(role.xdgSurface, &kSurfaceListener, nullptr);
    return role;
  }

  xdg_popup* openPopup(const Globals& globals, const Role& role, xdg_surface* parent) {
    xdg_positioner* positioner = xdg_wm_base_create_positioner(globals.wmBase);
    xdg_positioner_set_size(positioner, 10, 10);
    xdg_positioner_set_anchor_rect(positioner, 0, 0, 1, 1);
    xdg_popup* popup = xdg_surface_get_popup(role.xdgSurface, parent, positioner);
    xdg_positioner_destroy(positioner);
    xdg_popup_add_listener(popup, &kPopupListener, nullptr);
    return popup;
  }

} // namespace

int main(int argc, char** argv) {
  const char* step = argc > 1 ? argv[1] : "";
  wl_display* display = wl_display_connect(nullptr);
  if (display == nullptr) {
    std::println(stderr, "popup-parent-client: cannot connect to WAYLAND_DISPLAY");
    return EXIT_FAILURE;
  }
  Globals globals;
  wl_registry_add_listener(wl_display_get_registry(display), &kRegistryListener, &globals);
  wl_display_roundtrip(display);
  if (globals.compositor == nullptr || globals.wmBase == nullptr) {
    std::println(stderr, "popup-parent-client: compositor is missing a required Wayland global");
    return EXIT_FAILURE;
  }

  const Role first = createRole(globals);
  const Role second = createRole(globals);
  if (std::strcmp(step, "unplaced-parent") == 0) {
    openPopup(globals, first, nullptr);
    openPopup(globals, second, first.xdgSurface);
    wl_surface_commit(second.surface);
  } else {
    const Role window = createRole(globals);
    xdg_toplevel* toplevel = xdg_surface_get_toplevel(window.xdgSurface);
    wl_surface_commit(window.surface);
    wl_display_roundtrip(display);
    xdg_popup* popup = openPopup(globals, first, window.xdgSurface);
    wl_surface_commit(first.surface);
    wl_display_roundtrip(display);
    if (std::strcmp(step, "gone-parent") == 0) {
      xdg_popup_destroy(popup);
      xdg_toplevel_destroy(toplevel);
      xdg_surface_destroy(window.xdgSurface);
      wl_display_roundtrip(display);
      openPopup(globals, second, first.xdgSurface);
      wl_surface_commit(second.surface);
    } else if (std::strcmp(step, "gone-window") == 0) {
      xdg_toplevel_destroy(toplevel);
      wl_display_roundtrip(display);
      wl_surface_commit(first.surface);
      openPopup(globals, second, first.xdgSurface);
      wl_surface_commit(second.surface);
    } else {
      std::println(stderr, "popup-parent-client: unknown step '{}'", step);
      return EXIT_FAILURE;
    }
  }
  wl_display_roundtrip(display);
  if (wl_display_roundtrip(display) < 0) {
    std::println(stderr, "popup-parent-client: connection lost, protocol error {}", wl_display_get_error(display));
    return EXIT_FAILURE;
  }
  std::println("done");
  wl_display_disconnect(display);
  return EXIT_SUCCESS;
}
