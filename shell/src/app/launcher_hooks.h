#pragma once

#include "config/config_service.h"
#include "i18n/i18n.h"
#include "launcher/app_provider.h"
#include "launcher/panel_provider.h"
#include "launcher/session_provider.h"
#include "shell/control_center/control_center_panel.h"
#include "shell/shortcuts/shortcut_registry.h"
#include "shell/shortcuts/shortcut_services.h"
#include "shell/panel/panel_manager.h"
#include "session/session_action_runner.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The argument of each must outlive whatever holds the result.

[[nodiscard]] inline ActivationTokenRequest launcherActivationOf(PanelManager& panels) {
  return [&panels](std::function<void(const std::string&)> done) {
    panels.requestActivationToken("launcher", std::move(done));
  };
}

[[nodiscard]] inline AppProvider::SurfaceContext launcherSurfaceOf(PanelManager& panels) {
  return [&panels] { return panels.popupParentContextForPanel("launcher"); };
}

[[nodiscard]] inline PanelProvider::Hooks
panelHooksOf(PanelManager& panels, const ConfigService& config, const ShortcutServices& services) {
  // Every switch with a service behind it. Recording is a command: it waits until the launcher is off the screen.
  const std::pair<std::string_view, bool> toggles[]{
      {"wifi", services.network != nullptr},
      {"bluetooth", services.bluetooth != nullptr},
      {"hotspot", services.hotspot != nullptr},
      {"airplane", true},
      {"notification", services.notifications != nullptr},
      {"dark_mode", services.theme != nullptr},
      {"nightlight", services.nightLight != nullptr},
      {"caffeine", services.idleInhibitor != nullptr},
      {"lid_keep_awake", services.idleInhibitor != nullptr},
      {"rotation_lock", services.rotationLock != nullptr},
      {"mic_mute", services.audio != nullptr},
  };
  auto shortcuts = std::make_shared<std::vector<std::unique_ptr<Shortcut>>>();
  for (const auto& [id, present] : toggles) {
    if (!present) {
      continue;
    }
    if (auto shortcut = ShortcutRegistry::create(id, services)) {
      shortcuts->push_back(std::move(shortcut));
    }
  }
  return {
      .tabs =
          [&config] {
            std::vector<PanelTab> tabs;
            for (const auto& tab : ControlCenterPanel::visibleTabsForLauncher(&config)) {
              tabs.push_back(
                  {.key = std::string(tab.key), .title = i18n::tr(tab.titleKey), .glyph = std::string(tab.glyph)}
              );
            }
            return tabs;
          },
      .switches =
          [&config, shortcuts] {
            std::vector<PanelSwitch> switches;
            for (const auto& shortcut : *shortcuts) {
              const auto id = shortcut->id();
              if (!ShortcutRegistry::isAvailable(id, config.config())) {
                continue;
              }
              const std::string name = shortcut->defaultLabel();
              // A stateful tile (Night Light's schedule, a joined network) names its state as the Control Center tile
              // does.
              std::string subtitle = shortcut->displayLabel();
              if (subtitle == name) {
                subtitle = i18n::tr("launcher.providers.panel.builtin.control-center");
              }
              switches.push_back({
                  .id = std::string(id),
                  .title = id == "notification" ? i18n::tr("control-center.detail.focus.dnd") : name,
                  .name = name,
                  .subtitle = std::move(subtitle),
                  .glyph = shortcut->displayIcon(),
                  .enabled = shortcut->enabled(),
                  .on = shortcut->active(),
                  .click = [shortcuts, target = shortcut.get()] { target->onClick(); },
              });
            }
            return switches;
          },
      .panelIds = [&panels] { return panels.availablePanelIds(); },
      .open = [&panels](std::string id, std::string context) {
        panels.openFromLauncher(std::move(id), std::move(context));
      },
  };
}

[[nodiscard]] inline SessionProvider::Hooks sessionHooksOf(SessionActionRunner& runner) {
  return {
      .run =
          [&runner](const SessionAction& action) {
            runner.invoke(action, {}, SessionActionRunner::PowerInteraction::Manual);
          },
      .rebootToFirmware = [&runner] { runner.requestFirmwareReboot(true); },
  };
}
