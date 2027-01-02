#include "system/app_handoff.h"

#include "app_catalog/desktop_entry.h"
#include "core/process/process.h"
#include "dock/dock_drop.h"
#include "system/desktop_entry_launch.h"
#include "util/event_link.h"
#include "util/string_utils.h"

#include <algorithm>
#include <chrono>
#include <sstream>
#include <utility>
#include <vector>

namespace app_handoff {
  namespace {
    constexpr auto kRunner = "droiduin";
    constexpr std::string_view kEntryPrefix = "droiduin-";
    // Longer than the three seconds the runner gives the app.
    constexpr auto kPatience = std::chrono::seconds(5);
    constexpr std::size_t kMostOutput = 64 * 1024;

    void ask(std::vector<std::string> args, const std::function<void(std::string)>& done) {
      const bool started = process::runAsync(
          args,
          {.stdOut = {}, .stdErr = {},
           .onExit = [done](const process::RunResult& result) { done(result ? result.out : std::string{}); }},
          {.timeout = kPatience, .maxOutputBytes = kMostOutput}
      );
      if (!started) {
        done({});
      }
    }
  } // namespace

  std::string_view androidPackage(std::string_view desktopId) {
    if (!desktopId.starts_with(kEntryPrefix)) {
      return {};
    }
    desktopId.remove_prefix(kEntryPrefix.size());
    if (desktopId.ends_with(".desktop")) {
      desktopId.remove_suffix(std::string_view(".desktop").size());
    }
    return desktopId;
  }

  void askAddress(const std::string& package, std::function<void(std::string url)> done) {
    ask({kRunner, "link", package}, [done = std::move(done)](const std::string& answer) {
      std::string url = StringUtils::trim(answer);
      done(event_link::isWebLink(url) ? std::move(url) : std::string{});
    });
  }

  void findApp(const std::string& url, std::function<void(std::optional<DesktopEntry> app)> done) {
    if (!event_link::isWebLink(url) || !process::commandExists(kRunner)) {
      done(std::nullopt);
      return;
    }
    ask({kRunner, "opens", url}, [done = std::move(done)](const std::string& answer) {
      const auto& entries = desktopEntries();
      std::istringstream lines(answer);
      for (std::string package; std::getline(lines, package);) {
        const auto entry = std::ranges::find_if(entries, [&](const DesktopEntry& candidate) {
          return !package.empty() && androidPackage(candidate.id) == package;
        });
        if (entry != entries.end()) {
          done(*entry);
          return;
        }
      }
      done(std::nullopt);
    });
  }

  bool openIn(const DesktopEntry& app, const std::string& url, const std::string& activationToken) {
    desktop_entry_launch::LaunchOptions options;
    options.activationToken = activationToken;
    return shell::dock::launchDropExecs(app, shell::dock::execLines(app.exec, url), std::move(options)) > 0;
  }

} // namespace app_handoff
