#pragma once

#include "config/stored_state.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class ConfigService;
enum class ThemeMode : std::uint8_t;

struct WallpaperFavorite {
  std::string path; // Expanded and normalized; the identity used for matching.
  // Path as written in config (may hold ~ or $VAR), written back on save; empty for favorites added at runtime.
  std::string configuredPath;
  std::optional<ThemeMode> themeMode;

  bool operator==(const WallpaperFavorite&) const = default;
};

// The chosen pictures and the favorites (the app-managed tables of [wallpaper] in the overrides file), and applying a
// picture with its theme.
class WallpaperChoices final : public andromeda::config::StoredState {
public:
  using ChangeCallback = std::function<void()>;

  // RAII scope that coalesces wallpaper changes: the reload, the reload callbacks and the wallpaper callback that the
  // choices inside it call for run once, at the end of the outermost scope.
  class Batch {
  public:
    explicit Batch(WallpaperChoices& choices);
    ~Batch();
    Batch(const Batch&) = delete;
    Batch& operator=(const Batch&) = delete;

  private:
    WallpaperChoices& m_choices;
  };

  explicit WallpaperChoices(ConfigService& store) : m_store(store) {}

  [[nodiscard]] std::string getWallpaperPath(const std::string& connectorName) const;
  [[nodiscard]] const std::unordered_map<std::string, std::string>& monitorWallpaperPaths() const {
    return m_monitorPaths;
  }
  [[nodiscard]] std::string getDefaultWallpaperPath() const;
  // The bundled wallpaper while nothing is chosen, else last applied, else default. Drives palette generation and template previews.
  [[nodiscard]] std::string getPaletteWallpaperPath() const;
  // Greeter sync fallback when no monitor-specific path is chosen.
  [[nodiscard]] std::string getGreeterSyncWallpaperPath() const;
  void setWallpaperPath(const std::optional<std::string>& connectorName, const std::string& path);
  void setWallpaperChangeCallback(ChangeCallback callback);

  [[nodiscard]] const std::vector<WallpaperFavorite>& wallpaperFavorites() const noexcept { return m_favorites; }
  [[nodiscard]] bool isWallpaperFavorite(std::string_view path) const;
  [[nodiscard]] const WallpaperFavorite* wallpaperFavorite(std::string_view path) const;
  void addWallpaperFavorite(std::string path, const std::optional<WallpaperFavorite>& preset = std::nullopt);
  void removeWallpaperFavorite(std::string_view path);
  void setWallpaperFavoriteThemeMode(std::string_view path, ThemeMode themeMode);
  void applyWallpaperSelection(
      const std::optional<std::string>& connectorName, const std::string& path, const WallpaperFavorite* applyTheme,
      const std::vector<std::string>& allConnectors
  );

  void read(const toml::table& tables) override;
  void clear() override;
  [[nodiscard]] std::function<void()> watchChanges() override;
  [[nodiscard]] std::shared_ptr<void> holdAnnouncements() override;
  void dropCallbacks() override;
  void setupCompleted() override;

private:
  // What a written choice still has to announce, each value covering those before it.
  enum class Notice : std::uint8_t { None, Callback, Reload };

  void announce(Notice notice);
  [[nodiscard]] bool hasConfiguredWallpaper() const;
  // The bundled picture while nothing is chosen, else empty. A plain color is a choice; an empty path is none.
  [[nodiscard]] std::string unchosenWallpaperPath() const;
  void syncFavoritesToOverrides();

  ConfigService& m_store;
  std::string m_defaultPath;
  std::string m_lastPath;
  std::unordered_map<std::string, std::string> m_monitorPaths;
  std::vector<WallpaperFavorite> m_favorites;
  int m_batchDepth = 0;
  Notice m_notice = Notice::None;
  ChangeCallback m_changeCallback;
};

// The choices a store holds. Throws std::logic_error when the program lists no wallpaper feature.
[[nodiscard]] WallpaperChoices& wallpaperChoices(ConfigService& store);
[[nodiscard]] const WallpaperChoices& wallpaperChoices(const ConfigService& store);
