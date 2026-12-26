// Maps an X11 window and logs the sizes an X11 program works with: `screen WxH` for the X screen, now and whenever it
// changes, and `window WxH` for every size its window gets.
// Usage: xwayland-size-client CLASS X Y W H [fullscreen]. With POPUP=X,Y,W,H it also maps a red override-redirect window
// there, in X coordinates, as a toolkit does with a menu.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <print>
#include <string>
#include <string_view>
#include <xcb/xcb.h>

namespace {

  xcb_atom_t atom(xcb_connection_t* connection, std::string_view name) {
    const auto cookie = xcb_intern_atom(connection, 0, static_cast<uint16_t>(name.size()), name.data());
    xcb_intern_atom_reply_t* reply = xcb_intern_atom_reply(connection, cookie, nullptr);
    const xcb_atom_t value = reply != nullptr ? reply->atom : xcb_atom_t{XCB_ATOM_NONE};
    std::free(reply);
    return value;
  }

  xcb_window_t createWindow(
      xcb_connection_t* connection, const xcb_screen_t* screen, const std::array<int, 4>& box, uint32_t color, bool popup
  ) {
    const xcb_window_t window = xcb_generate_id(connection);
    const std::array<uint32_t, 3> values{color, popup ? 1U : 0U, XCB_EVENT_MASK_STRUCTURE_NOTIFY};
    xcb_create_window(
        connection, XCB_COPY_FROM_PARENT, window, screen->root, static_cast<int16_t>(box[0]), static_cast<int16_t>(box[1]),
        static_cast<uint16_t>(box[2]), static_cast<uint16_t>(box[3]), 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
        screen->root_visual, XCB_CW_BACK_PIXEL | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK, values.data()
    );
    return window;
  }

} // namespace

int main(int argc, char** argv) {
  if (argc != 6 && argc != 7) {
    std::println(stderr, "usage: xwayland-size-client CLASS X Y W H [fullscreen]");
    return 2;
  }
  setvbuf(stdout, nullptr, _IOLBF, 0);
  xcb_connection_t* connection = xcb_connect(nullptr, nullptr);
  if (xcb_connection_has_error(connection) != 0) {
    std::println(stderr, "no X server");
    return 1;
  }
  const xcb_screen_t* screen = xcb_setup_roots_iterator(xcb_get_setup(connection)).data;
  const uint32_t rootEvents = XCB_EVENT_MASK_STRUCTURE_NOTIFY;
  xcb_change_window_attributes(connection, screen->root, XCB_CW_EVENT_MASK, &rootEvents);
  // Read now, not from the connection setup: the screen can change size while Xwayland runs.
  if (xcb_get_geometry_reply_t* root =
          xcb_get_geometry_reply(connection, xcb_get_geometry(connection, screen->root), nullptr)) {
    std::println("screen {}x{}", root->width, root->height);
    std::free(root);
  }

  // Asked for before the window exists, so that everything about it reaches the X server at once: a program with its
  // atoms at hand does the same, and the window manager hears of the window only when it is already to be mapped.
  const xcb_atom_t state = atom(connection, "_NET_WM_STATE");
  const xcb_atom_t fullscreen = atom(connection, "_NET_WM_STATE_FULLSCREEN");
  const std::array<int, 4> box{std::atoi(argv[2]), std::atoi(argv[3]), std::atoi(argv[4]), std::atoi(argv[5])};
  const xcb_window_t window = createWindow(connection, screen, box, 0x306090, false);
  const std::string name = argv[1];
  const std::string wmClass = name + '\0' + name + '\0';
  xcb_change_property(
      connection, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8, static_cast<uint32_t>(name.size()),
      name.data()
  );
  xcb_change_property(
      connection, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 8,
      static_cast<uint32_t>(wmClass.size()), wmClass.data()
  );
  if (argc == 7) {
    xcb_change_property(connection, XCB_PROP_MODE_REPLACE, window, state, XCB_ATOM_ATOM, 32, 1, &fullscreen);
  }
  xcb_map_window(connection, window);

  if (const char* popup = std::getenv("POPUP")) {
    std::array<int, 4> menu{};
    if (std::sscanf(popup, "%d,%d,%d,%d", menu.data(), &menu[1], &menu[2], &menu[3]) != 4) { // NOLINT(cert-err34-c)
      std::println(stderr, "POPUP is X,Y,W,H");
      return 2;
    }
    const xcb_window_t menuWindow = createWindow(connection, screen, menu, 0xff0000, true);
    xcb_change_property(
        connection, XCB_PROP_MODE_REPLACE, menuWindow, XCB_ATOM_WM_TRANSIENT_FOR, XCB_ATOM_WINDOW, 32, 1, &window
    );
    xcb_map_window(connection, menuWindow);
  }
  xcb_flush(connection);

  while (xcb_generic_event_t* event = xcb_wait_for_event(connection)) {
    if ((event->response_type & 0x7F) == XCB_CONFIGURE_NOTIFY) {
      const auto* configure = reinterpret_cast<const xcb_configure_notify_event_t*>(event);
      if (configure->window == screen->root) {
        std::println("screen {}x{}", configure->width, configure->height);
      } else if (configure->window == window) {
        std::println("window {}x{}", configure->width, configure->height);
      }
    }
    std::free(event);
  }
  xcb_disconnect(connection);
  return 0;
}
