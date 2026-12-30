#include "util/surface_client.h"

#include "wlr.h"

namespace andromeda {

  pid_t surfaceClientPid(const wlr_surface* surface) {
    if (surface == nullptr || surface->resource == nullptr) {
      return -1;
    }
    pid_t pid = -1;
    wl_client_get_credentials(wl_resource_get_client(surface->resource), &pid, nullptr, nullptr);
    return pid > 0 ? pid : -1;
  }

} // namespace andromeda
