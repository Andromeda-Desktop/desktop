#pragma once

// app_launch::openUri for the terminal on every platform. On Linux it is andromeda-services's, which mints the activation
// token for the app it opens and hands it to D-Bus-activated apps too. andromeda-services (D-Bus, systemd) is not built
// for macOS, and there an opened app has no activation token to take: a plain GIO launch.
#if defined(__APPLE__)
#include <gio/gio.h>

#include <functional>
#include <string>

namespace app_launch {

  using Minter = std::function<std::string(const std::string& appId)>;

  inline bool openUri(const std::string& uri, const Minter& /*mint*/, GError** error) {
    return g_app_info_launch_default_for_uri(uri.c_str(), nullptr, error) == TRUE;
  }

} // namespace app_launch
#else
#include "system/launch_context.h"
#endif
