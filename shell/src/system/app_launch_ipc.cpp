#include "system/app_launch_ipc.h"

#include "cli/schema_msg.h"
#include "compositors/compositor_platform.h"
#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "system/app_launch_settings.h"
#include "config/config_types.h"
#include "core/log.h"
#include "ipc/ipc_service.h"
#include "system/default_app_candidates.h"
#include "system/desktop_entry_launch.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>
#include <utility>

namespace {
  constexpr Logger kLog("app");

  // Launches as the launcher and the dock do: with the settings' launch options, and a token with the app id, so the
  // compositor shows launch feedback, boosts the launch and logs its time.
  class Launch {
  public:
    Launch(
        const IpcService& ipc, const ConfigService& config, ShellWaylandConnection& wayland,
        const CompositorPlatform& platform
    )
        : m_ipc(ipc), m_config(config), m_wayland(wayland), m_platform(platform) {}

    void operator()(const DesktopEntry& entry, const std::optional<DesktopAction>& action) const {
      const auto& context = m_ipc.invocationContext();
      const std::uint32_t grant = context.has_value() ? context->actionGrant : 0;
      desktop_entry_launch::LaunchOptions options{
          .runAsSystemdService = launchAppsAsSystemdServices(m_config.config()),
          .dbusActivatable = entry.dbusActivatable,
          .dbusAppId = entry.id,
      };
      auto launch = [&wayland = m_wayland, entry, action, options, grant](std::string token) mutable {
        wayland.nameActivationToken(grant, token);
        options.activationToken = std::move(token);
        const bool launched = action.has_value()
            ? desktop_entry_launch::launchAction(*action, entry.id, entry.workingDir, entry.terminal, options)
            : desktop_entry_launch::launchEntry(entry, options);
        if (!launched) {
          kLog.warn("ipc launch: failed to launch '{}'", entry.id);
        }
      };
      if (m_platform.hasXdgActivation()) {
        m_platform.requestActivationTokenAsync(nullptr, entry.id, std::move(launch));
      } else {
        launch({});
      }
    }

  private:
    const IpcService& m_ipc;
    const ConfigService& m_config;
    ShellWaylandConnection& m_wayland;
    const CompositorPlatform& m_platform;
  };
} // namespace

std::expected<DefaultAppChoice, std::string> resolveDefaultApp(const std::string& name) {
  using default_apps::Category;
  static constexpr std::array<std::pair<std::string_view, Category>, 5> kCategories{{
      {"terminal", Category::Terminal},
      {"files", Category::FileManager},
      {"browser", Category::WebBrowser},
      {"mail", Category::Mail},
      {"editor", Category::TextEditor},
  }};
  const auto* match =
      std::ranges::find(kCategories, std::string_view(name), &std::pair<std::string_view, Category>::first);
  if (match == kCategories.end()) {
    return std::unexpected("error: unknown category '" + name + "'\n");
  }
  const auto& entries = desktopEntries();
  const std::string current = default_apps::effectiveDefault(match->second);
  const DesktopEntry* entry = nullptr;
  if (match->second == Category::FileManager && !current.empty()) {
    const auto chosen = std::ranges::find_if(entries, [&current](const DesktopEntry& installed) {
      return (installed.dbusActivatable || !installed.exec.empty()) && installed.id + ".desktop" == current;
    });
    if (chosen != entries.end()) {
      entry = &*chosen;
    }
  }
  if (entry == nullptr) {
    const auto candidates = default_apps::candidatesForCategory(entries, match->second);
    const auto picked = std::ranges::find(candidates, current, [](const DesktopEntry* e) { return e->id + ".desktop"; });
    entry = picked != candidates.end() ? *picked : (candidates.empty() ? nullptr : candidates.front());
  }
  if (entry == nullptr) {
    return std::unexpected("error: no " + name + " app installed\n");
  }
  // A new window each time, as Win+E does, when the app offers one; otherwise the app decides (most focus).
  const auto newWindow = std::ranges::find(entry->actions, std::string_view("new-window"), &DesktopAction::id);
  return DefaultAppChoice{
      .entry = *entry,
      .action = newWindow != entry->actions.end() ? std::optional<DesktopAction>(*newWindow) : std::nullopt,
  };
}

void registerAppLaunchIpc(
    IpcService& ipc, const ConfigService& config, ShellWaylandConnection& wayland, const CompositorPlatform& platform
) {
  const Launch launch(ipc, config, wayland, platform);
  ipc.bind(noctalia::cli::msg::appLaunch, [launch](const std::string& args) -> std::string {
    const std::string id = StringUtils::trim(args);
    const auto& entries = desktopEntries();
    const auto entry = std::ranges::find_if(entries, [&id](const DesktopEntry& installed) {
      return namesDesktopEntry(id, installed.id);
    });
    if (entry == entries.end()) {
      return "error: no desktop entry '" + id + "'\n";
    }
    launch(*entry, std::nullopt);
    return "ok\n";
  });
  ipc.bind(noctalia::cli::msg::defaultAppOpen, [launch](const std::string& args) -> std::string {
    const auto choice = resolveDefaultApp(StringUtils::trim(args));
    if (!choice.has_value()) {
      return choice.error();
    }
    launch(choice->entry, choice->action);
    return "ok\n";
  });
}
