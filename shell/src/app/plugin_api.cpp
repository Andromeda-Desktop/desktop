#include "app/plugin_api.h"

#include "calendar/calendar_service.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "config/config_types.h"
#include "config/theme_settings.h"
#include "core/log.h"
#include "idle/plugin_idle_watches.h"
#include "scripting/script_api_context.h"
#include "shell/desktop_layer/desktop_widgets_controller.h"
#include "shell/desktop/wallpaper_mask.h"
#include "shell/panel/panel_manager.h"
#include "shell/plugin_layer/plugin_layer_host.h"
#include "shell/wallpaper/wallpaper.h"
#include "system/location_settings.h"
#include "theme/theme_service.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_paths.h"
#include "wallpaper/wallpaper_settings.h"
#include "wayland/wayland_connection.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
  constexpr Logger kLog("app");
} // namespace

void PluginApi::start() {
  const auto sync = [this] { m_services.scripts.setConfigSnapshot(m_services.config.configTable()); };
  sync();
  // Plugin scripts read the whole table.
  m_services.config.addReloadCallback(kEverySetting, sync, "script-config");
}

void PluginApi::connect() {
  m_connected = true;
  syncOutputs();
  connectWallpaper();

  auto& scripts = m_services.scripts;
  // Let a plugin toggle one of its own panels.
  scripts.setTogglePanelHook([this](const std::string& panelId) { m_services.panels.togglePanel(panelId); });
  scripts.setIdleWatchHook([this](
                               std::uint64_t hostId, int watchId, std::uint32_t timeoutMs, bool ignoreInhibitors,
                               scripting::ScriptApiContext::IdleWatchDelivery delivery
                           ) {
    m_services.idleWatches.watch(hostId, watchId, timeoutMs, ignoreInhibitors, std::move(delivery));
  });
  scripts.setIdleUnwatchHook([this](std::uint64_t hostId, int watchId) {
    m_services.idleWatches.unwatch(hostId, watchId);
  });
  scripts.setReleaseIdleWatchesHook([this](std::uint64_t hostId) { m_services.idleWatches.release(hostId); });
  scripts.setLayerCommandHook([this](
                                  scripting::PluginLayerCommand command, const std::string& entryId,
                                  const scripting::PluginLayerConfigPatch& patch
                              ) { m_services.layers.command(command, entryId, patch); });
  scripts.setOpenPluginSettingsHook([this](const std::string& pluginId) {
    if (!m_services.panels.openPluginSettings(pluginId)) {
      kLog.warn("plugin openSettings ignored: \"{}\" has no settings", pluginId);
    }
  });
}

void PluginApi::connectWallpaper() {
  auto& scripts = m_services.scripts;
  // Let a plugin (e.g. mpvpaper) take over an output's wallpaper surface.
  scripts.setWallpaperEnabledHook([this](std::uint64_t ownerId, const std::string& connector, bool enabled) {
    m_services.wallpaper.setOutputExternallyManaged(ownerId, connector, !enabled);
  });
  // Let a plugin apply a wallpaper image (e.g. wallhaven)
  scripts.setWallpaperHook([this](const std::string& connector, const std::string& path) {
    const std::optional<std::string> target = connector.empty() ? std::nullopt : std::optional<std::string>{connector};
    if (!m_services.wallpaper.applyWallpaperImage(target, path)) {
      kLog.warn("plugin setWallpaper failed for \"{}\"", path);
    }
  });
  scripts.setWallpaperMaskHook([this](
                                   std::uint64_t ownerId, const std::string& outputName, const std::string& path,
                                   const std::string& wallpaperPath
                               ) {
    m_services.desktopWidgets.setWallpaperMask(
        ownerId, outputName,
        path.empty() ? std::nullopt
                     : std::optional(OutputWallpaperMask{
                           .ownerId = ownerId, .path = path, .wallpaperPath = wallpaperPath
                       })
    );
  });
  scripts.setReleaseWallpaperHook([this](std::uint64_t ownerId) {
    m_services.desktopWidgets.clearWallpaperMasks(ownerId);
    m_services.wallpaper.releaseExternallyManagedOutputs(ownerId);
  });
}

void PluginApi::followTheme() {
  syncWallpaperDirectory();
  syncTimeFormats();
  m_services.config.addReloadCallback(
      // The directory follows the light or dark mode too.
      [](const ConfigChangeSet& change) {
        return change.changed<WallpaperConfig>() || change.changed<ThemeConfig>() || change.changed<LocationConfig>();
      },
      [this] { syncWallpaperDirectory(); }, "wallpaper-directory"
  );
  m_services.config.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) {
          return std::tie(localeSettings(config).timeFormat, localeSettings(config).dateFormat);
        });
      },
      [this] { syncTimeFormats(); }, "shell-time-formats"
  );
}

void PluginApi::onThemeResolved() {
  m_services.scripts.setDarkMode(!m_services.theme.isLightMode());
  syncWallpaperDirectory();
}

void PluginApi::syncOutputs() {
  if (!m_connected) {
    return;
  }
  std::vector<scripting::ScriptOutputInfo> infos;
  std::unordered_map<std::string, std::string> wallpaperPaths;
  wl_output* const focused = m_services.platform.preferredInteractiveOutput();
  for (const auto& out : m_services.wayland.outputs()) {
    if (!out.done || out.connectorName.empty()) {
      continue;
    }
    infos.push_back({
        .name = out.connectorName,
        .description = out.description,
        .width = out.effectiveLogicalWidth(),
        .height = out.effectiveLogicalHeight(),
        .x = out.logicalX,
        .y = out.logicalY,
        .scale = out.scale,
        .focused = out.output == focused,
    });
    wallpaperPaths.insert_or_assign(
        out.connectorName, wallpaperChoices(m_services.config).getWallpaperPath(out.connectorName)
    );
  }
  m_services.scripts.setOutputs(std::move(infos));
  m_services.scripts.setWallpaperPaths(std::move(wallpaperPaths));
}

void PluginApi::setCalendar(const CalendarSnapshot& snapshot) {
  if (!snapshot.valid) {
    m_services.scripts.setCalendarEvents(nullptr);
    return;
  }
  const auto milliseconds = [](auto time) {
    return std::chrono::duration<double, std::milli>(time.time_since_epoch()).count();
  };
  std::vector<scripting::ScriptCalendarEvent> events;
  events.reserve(snapshot.events.size());
  for (const CalendarEvent& event : snapshot.events) {
    events.push_back(
        scripting::ScriptCalendarEvent{
            .id = event.id,
            .title = event.title,
            .calendarName = event.calendarName,
            .colorHex = event.colorHex,
            .location = event.location,
            .url = event.url,
            .startMs = milliseconds(event.start),
            .endMs = milliseconds(event.end),
            .allDay = event.allDay,
        }
    );
  }
  m_services.scripts.setCalendarEvents(
      std::make_shared<const std::vector<scripting::ScriptCalendarEvent>>(std::move(events))
  );
}

void PluginApi::syncWallpaperDirectory() {
  // Wallpapers are a shell surface, so they follow the shell's own mode.
  const ThemeMode mode = m_services.theme.isLightMode() ? ThemeMode::Light : ThemeMode::Dark;
  m_services.scripts.setWallpaperDirectory(
      wallpaper::resolveGlobalWallpaperDirectory(wallpaperSettings(m_services.config.config()), mode)
  );
}

void PluginApi::syncTimeFormats() {
  m_services.scripts.setTimeFormat(localeSettings(m_services.config.config()).timeFormat);
  m_services.scripts.setDateFormat(localeSettings(m_services.config.config()).dateFormat);
}
