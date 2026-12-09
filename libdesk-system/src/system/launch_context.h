#pragma once

#include <gio/gio.h>

#include <memory>
#include <string>

namespace app_launch {

  struct ContextUnref {
    void operator()(GAppLaunchContext* context) const noexcept { g_object_unref(context); }
  };
  using Context = std::unique_ptr<GAppLaunchContext, ContextUnref>;

  // A GIO launch context that hands `activationToken` to the launched app, so its window comes to the front: as the
  // startup id GIO sends in a D-Bus activation and sets for a StartupNotify app, and in every spawned app's environment.
  // An empty token gives a plain context.
  [[nodiscard]] Context context(const std::string& activationToken);

} // namespace app_launch
