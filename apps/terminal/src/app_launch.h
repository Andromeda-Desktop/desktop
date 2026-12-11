#pragma once

// app_launch::context(token) for the terminal on every platform. On Linux it is libdesk-system's, which hands the
// activation token to D-Bus-activated apps too. libdesk-system (D-Bus, systemd) is not built for macOS, and there an
// opened app has no activation token to take: a plain GIO launch context.
#if defined(__APPLE__)
#include <gio/gio.h>

#include <memory>
#include <string>

namespace app_launch {

  struct ContextUnref {
    void operator()(GAppLaunchContext* context) const noexcept { g_object_unref(context); }
  };
  using Context = std::unique_ptr<GAppLaunchContext, ContextUnref>;

  [[nodiscard]] inline Context context(const std::string& /*activationToken*/) { return Context(g_app_launch_context_new()); }

} // namespace app_launch
#else
#include "system/launch_context.h"
#endif
