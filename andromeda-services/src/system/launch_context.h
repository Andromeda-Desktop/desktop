#pragma once

#include "protocols/heap.h"

#include <gio/gio.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace app_launch {

  struct ContextUnref {
    heap::HugePagesForChild hugePages; // GIO starts the app while the context lives
    void operator()(GAppLaunchContext* context) const noexcept { g_object_unref(context); }
  };
  using Context = std::unique_ptr<GAppLaunchContext, ContextUnref>;

  // A GIO launch context that hands `activationToken` to the launched app, so its window comes to the front: as the
  // startup id GIO sends in a D-Bus activation and sets for a StartupNotify app, and in every spawned app's environment.
  // An empty token gives a plain context. With `app`, the process also starts on the graphics card chosen for that app
  // (app_graphics.h).
  [[nodiscard]] Context context(const std::string& activationToken, GAppInfo* app = nullptr);

  // Mints an activation token that names `appId` (empty: names no app).
  using Minter = std::function<std::string(const std::string& appId)>;

  // The app id an activation token names for `app` (GTK 4's rule): a Flatpak's own id, else the desktop id without
  // .desktop. The compositor wakes a frozen app that a live token names.
  [[nodiscard]] std::string appIdOf(GAppInfo* app);
  // appIdOf the program that openUri picks for `uri`; empty without one.
  [[nodiscard]] std::string appIdForUri(const std::string& uri);

  // A narrow caller policy may handle one already-selected native handler.
  // nullopt uses ordinary GIO; true/false is terminal. No resolver is called for a portal fallback.
  using NativeOpen = std::function<std::optional<bool>(GAppInfo*, GList*, const std::string&, GError**)>;

  // g_app_info_launch_uris with one token, minted before the launch for `app`.
  bool launchUris(GAppInfo* app, GList* uris, const Minter& mint, GError** error, const NativeOpen& native = {});
  // g_app_info_launch_default_for_uri, resolved the way GIO resolves it, with one token minted for the app it picks.
  bool openUri(const std::string& uri, const Minter& mint, GError** error, const NativeOpen& native = {});

  // One ordered launch per default application. A failed group reports its first input index.
  void openUris(const std::vector<std::string>& uris, const Minter& mint,
                const std::function<void(std::size_t, const GError*)>& failed, const NativeOpen& native = {});

} // namespace app_launch
