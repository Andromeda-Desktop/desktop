#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// The apps that keep a session end waiting, as its sheet lists them: one row per app, whatever its windows.
namespace session_end {

  struct OpenWindow {
    std::string id;
    std::string appId;
    std::string name; // the app's, else the window's title
    bool notResponding = false;
  };

  // An app that asked the Inhibit portal to delay the logout.
  struct LogoutHold {
    std::string appId;
    std::string name;
    std::string reason;
  };

  struct BlockingApp {
    std::string key; // names the row across updates
    std::string appId;
    std::string name;
    std::string reason;
    // Into the open windows; empty for an app that only holds the logout.
    std::vector<std::size_t> windows;
    // Those of `windows` that miss their ping.
    std::vector<std::size_t> stuck;
  };

  // Stuck apps first, then those that give a reason, each group by name. A window without an app id is an app of its own.
  [[nodiscard]] inline std::vector<BlockingApp>
  blockingApps(std::span<const OpenWindow> windows, std::span<const LogoutHold> holds) {
    std::vector<BlockingApp> apps;
    const auto rowOf = [&apps](const std::string& key, const auto& from) -> BlockingApp& {
      if (const auto it = std::ranges::find(apps, key, &BlockingApp::key); it != apps.end()) {
        return *it;
      }
      return apps.emplace_back(BlockingApp{.key = key, .appId = from.appId, .name = from.name});
    };
    for (std::size_t i = 0; i < windows.size(); ++i) {
      const OpenWindow& window = windows[i];
      BlockingApp& app = rowOf(window.appId.empty() ? "window:" + window.id : "app:" + window.appId, window);
      app.windows.push_back(i);
      if (window.notResponding) {
        app.stuck.push_back(i);
      }
    }
    for (const LogoutHold& hold : holds) {
      BlockingApp& app = rowOf("app:" + hold.appId, hold);
      if (app.reason.empty()) {
        app.reason = hold.reason;
      }
    }
    const auto place = [](const BlockingApp& app) {
      std::string name = app.name;
      std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return std::tuple(!app.stuck.empty() ? 0 : !app.reason.empty() ? 1 : 2, std::move(name), app.key);
    };
    std::ranges::sort(apps, {}, place);
    return apps;
  }

} // namespace session_end
