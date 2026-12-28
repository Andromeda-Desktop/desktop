#include "launcher/dmenu_socket_path.h"
#include "protocols/shell_socket.h"
#include "protocols/xdg_dirs.h"

#include <cstdlib>

namespace andromeda::launcher {

  DmenuSocketPathResult resolveDmenuSocketPath(bool client) {
    const std::string runtime = xdg::runtimeDir();
    if (runtime.empty()) {
      return {.path = {}, .error = "XDG_RUNTIME_DIR is not set"};
    }

    const char* display = std::getenv("WAYLAND_DISPLAY");
    if (display == nullptr || display[0] == '\0') {
      return {.path = {}, .error = "WAYLAND_DISPLAY is not set"};
    }

    return {
        .path = client ? shell_runtime::clientDmenuSocketPath(runtime, display)
                       : shell_runtime::dmenuSocketPath(runtime, display),
        .error = {}
    };
  }

} // namespace andromeda::launcher
