#pragma once

#include "dbus/name_owner_watch.h"
#include "dbus/shell1/wallpaper_wire.h"

#include <functional>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <vector>

class ConfigService;
class SessionBus;
struct WaylandOutput;

// org.andromeda.Wallpaper1 (dbus/shell1/wallpaper_wire.h), and whether the Wallpaper app runs.
class WallpaperBusService {
public:
  WallpaperBusService(
      SessionBus& bus, ConfigService& config, std::function<const std::vector<WaylandOutput>&()> outputs,
      std::function<bool()> paletteIsLight
  );
  WallpaperBusService(const WallpaperBusService&) = delete;
  WallpaperBusService& operator=(const WallpaperBusService&) = delete;

  // Call after any change of the displays, the settings, the wallpapers or light and dark; signals what changed.
  void refresh();
  [[nodiscard]] bool appRunning() const noexcept { return !m_appOwner.empty(); }

private:
  struct State {
    std::vector<wallpaper_wire::Selection> outputs;
    wallpaper_wire::Selection all;
    wallpaper_wire::Selection lock;
    std::string fillMode;
    std::vector<wallpaper_wire::Favorite> favorites;
    bool lightMode = false;
    std::string sort;
    bool flatten = false;
  };

  [[nodiscard]] State state() const;
  [[nodiscard]] wallpaper_wire::Selection selection(const std::string& connector) const;
  [[nodiscard]] wallpaper_wire::Selection lockSelection() const;
  [[nodiscard]] std::vector<wallpaper_wire::Selection> outputSelections() const;
  [[nodiscard]] std::string fillMode() const;
  [[nodiscard]] std::vector<wallpaper_wire::Favorite> favorites() const;
  [[nodiscard]] bool lightMode() const;
  [[nodiscard]] std::string sortMode() const;

  void requireOutput(const std::string& output) const;
  void apply(const std::string& output, const std::string& value, bool favoriteTheme);
  void setFillMode(const std::string& mode);
  void addFavorite(const std::string& output, const std::string& path);
  void removeFavorite(const std::string& path);
  void setView(const std::string& sort, bool flatten);
  void setFolder(const std::string& output, const std::string& path);

  ConfigService& m_config;
  std::function<const std::vector<WaylandOutput>&()> m_outputs;
  std::function<bool()> m_paletteIsLight;
  std::unique_ptr<sdbus::IObject> m_object;
  NameOwnerWatch m_appWatch;
  std::string m_appOwner;
  State m_sent; // what the running app was last told
};
