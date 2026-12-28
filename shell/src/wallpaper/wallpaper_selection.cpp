#include "wallpaper/wallpaper_selection.h"

#include "config/config_service.h"
#include "config/config_types.h"
#include "config/theme_settings.h"
#include "util/file_utils.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_paths.h"
#include "wallpaper/wallpaper_settings.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <optional>

namespace {

  const WaylandOutput* outputFor(std::span<const WaylandOutput> outputs, std::string_view connector) {
    const auto it = std::ranges::find(outputs, connector, &WaylandOutput::connectorName);
    return connector.empty() || it == outputs.end() ? nullptr : &*it;
  }

} // namespace

std::vector<std::string> wallpaper::displayConnectors(std::span<const WaylandOutput> outputs) {
  std::vector<std::string> connectors;
  for (const auto& output : outputs) {
    if (!output.connectorName.empty()) {
      connectors.push_back(output.connectorName);
    }
  }
  return connectors;
}

std::string wallpaper::selectionDirectory(
    const WallpaperConfig& config, std::span<const WaylandOutput> outputs, std::string_view connector, ThemeMode mode
) {
  if (const auto* output = outputFor(outputs, connector); output != nullptr && config.perMonitorDirectories) {
    return resolveWallpaperDirectory(config, *output, mode);
  }
  return resolveGlobalWallpaperDirectory(config, mode);
}

std::vector<std::string> wallpaper::selectionDirectorySetting(
    const WallpaperConfig& config, std::span<const WaylandOutput> outputs, std::string_view connector, ThemeMode mode
) {
  const bool light = mode == ThemeMode::Light;
  const std::string themedKey = light ? "directory_light" : "directory_dark";
  if (const auto* output = outputFor(outputs, connector); output != nullptr && config.perMonitorDirectories) {
    const auto* entry = findWallpaperMonitorOverride(config, *output);
    if (entry == nullptr) {
      return {"wallpaper", "monitor", std::string(connector), "directory"};
    }
    const auto& themed = light ? entry->directoryLight : entry->directoryDark;
    return {"wallpaper", "monitor", entry->match, themed && !themed->empty() ? themedKey : std::string("directory")};
  }
  const std::string& themed = light ? config.directoryLight : config.directoryDark;
  return {"wallpaper", themed.empty() ? std::string("directory") : themedKey};
}

bool wallpaper::includesSubfolders(const ConfigService& config) {
  return config.stateBool("wallpaper_panel", "flatten").value_or(false);
}

std::string wallpaper::selectionWallpaper(const ConfigService& config, std::string_view connector) {
  const WallpaperChoices& choices = wallpaperChoices(config);
  return connector.empty() ? choices.getDefaultWallpaperPath() : choices.getWallpaperPath(std::string(connector));
}

bool wallpaper::samePicture(std::string_view a, std::string_view b) {
  return FileUtils::normalizeWallpaperPath(a) == FileUtils::normalizeWallpaperPath(b);
}

const WallpaperFavorite* wallpaper::favoriteTheme(const ConfigService& config, std::string_view path) {
  const WallpaperChoices& choices = wallpaperChoices(config);
  return choices.isWallpaperFavorite(path) ? choices.wallpaperFavorite(path) : nullptr;
}

void wallpaper::applySelection(
    ConfigService& config, std::span<const WaylandOutput> outputs, std::string_view connector, const std::string& path,
    const WallpaperFavorite* theme
) {
  wallpaperChoices(config).applyWallpaperSelection(
      connector.empty() ? std::optional<std::string>{} : std::optional<std::string>{std::string(connector)}, path,
      theme, displayConnectors(outputs)
  );
}

wallpaper::ReplacedSelection wallpaper::replacedSelection(
    const ConfigService& config, std::span<const WaylandOutput> outputs, std::string_view connector,
    std::string_view picked
) {
  ReplacedSelection replaced{
      .connector = std::string(connector),
      .picked = std::string(picked),
      .path = selectionWallpaper(config, connector),
      .themeMode = themeSettings(config.config()).mode,
  };
  if (connector.empty()) {
    for (auto& name : displayConnectors(outputs)) {
      std::string path = wallpaperChoices(config).getWallpaperPath(name);
      replaced.displays.emplace_back(std::move(name), std::move(path));
    }
  }
  return replaced;
}

void wallpaper::restoreSelection(
    ConfigService& config, std::span<const WaylandOutput> outputs, const ReplacedSelection& replaced
) {
  const WallpaperFavorite theme{.themeMode = replaced.themeMode};
  applySelection(config, outputs, replaced.connector, replaced.path, &theme);
  for (const auto& [name, path] : replaced.displays) {
    if (!path.empty() && !samePicture(path, replaced.path)) {
      applySelection(config, outputs, name, path, nullptr);
    }
  }
}
