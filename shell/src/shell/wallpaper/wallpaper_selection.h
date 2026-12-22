#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class ConfigService;
struct WallpaperConfig;
struct WallpaperFavorite;
struct WaylandOutput;
enum class ThemeMode : std::uint8_t;

// The per-display rules of picking a wallpaper, shared by the wallpaper panel and Settings. An empty connector is
// All Displays.
namespace wallpaper {

  [[nodiscard]] std::vector<std::string> displayConnectors(std::span<const WaylandOutput> outputs);

  [[nodiscard]] std::string selectionDirectory(
      const WallpaperConfig& config, std::span<const WaylandOutput> outputs, std::string_view connector, ThemeMode mode
  );

  // The setting that selectionDirectory() reads, so a folder written there takes effect.
  [[nodiscard]] std::vector<std::string> selectionDirectorySetting(
      const WallpaperConfig& config, std::span<const WaylandOutput> outputs, std::string_view connector, ThemeMode mode
  );

  [[nodiscard]] bool includesSubfolders(const ConfigService& config);
  [[nodiscard]] std::string selectionWallpaper(const ConfigService& config, std::string_view connector);
  [[nodiscard]] bool samePicture(std::string_view a, std::string_view b);
  // The theme a favourite picture brings with it, or null.
  [[nodiscard]] const WallpaperFavorite* favoriteTheme(const ConfigService& config, std::string_view path);
  void applySelection(
      ConfigService& config, std::span<const WaylandOutput> outputs, std::string_view connector,
      const std::string& path, const WallpaperFavorite* theme
  );

} // namespace wallpaper
