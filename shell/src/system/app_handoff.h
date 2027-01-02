#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

struct DesktopEntry;

// What the user looks at in an Android app, as its web address: where the app is, and which app here opens one.
namespace app_handoff {

  // The Android package of a desktop entry id or file name; empty for any other app.
  [[nodiscard]] std::string_view androidPackage(std::string_view desktopId);

  // Asks the running app for the address of what it shows. `done` runs on the main loop, with "" when it gives none.
  void askAddress(const std::string& package, std::function<void(std::string url)> done);

  // The installed Android app that opens this address, or nothing: then it is the browser's. `done` as above.
  void findApp(const std::string& url, std::function<void(std::optional<DesktopEntry> app)> done);

  // Opens the address in `app`. False when nothing was started.
  bool openIn(const DesktopEntry& app, const std::string& url, const std::string& activationToken);

} // namespace app_handoff
