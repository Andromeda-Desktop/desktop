#pragma once

#include "app/service_host.h"
#include "core/signal.h"
#include "core/timer_manager.h"
#include "wallpaper/wallpaper_depth.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class ConfigService;
class WaylandConnection;

// The lock clock's depth masks: the service when the helper and its model are installed, and what it makes them for.
class WallpaperDepthModule final : public ServiceModule {
public:
  struct Hooks {
    // Asks once, when masks can be made, to hear of a change of the desktop's wallpapers that need one and of the
    // wallpaper the lock editor's preview shows (empty: none).
    std::function<void(
        std::function<void()> desktopChanged, std::function<void(const std::string& path)> editorShows
    )> listen;
    // The still picture the lock screen shows on an output; empty for a live or no wallpaper.
    std::function<std::string(const std::string& connector)> lockPicture;
    std::function<std::vector<std::string>()> desktopPictures;
    std::function<void()> masksChanged;
  };

  WallpaperDepthModule(ConfigService& config, const WaylandConnection& wayland, Hooks hooks);

  [[nodiscard]] std::string_view name() const override { return "wallpaper-depth"; }
  // Subscribes to reloads itself, so that it runs after the wallpaper and the desktop widgets have applied them.
  void start(const Config& config) override;
  void stop() override;

  // The lock wallpapers of every output while the lock shows a glass clock over them sharp, the editor's preview, and
  // the desktop wallpapers under a glass clock that stands behind the scene.
  void sync();
  // Null: the helper or its model is not installed.
  [[nodiscard]] std::optional<WallpaperDepth::Status> status(const std::string& picture) const;

private:
  ConfigService& m_config;
  const WaylandConnection& m_wayland;
  Hooks m_hooks;
  // Null without the helper and its model.
  std::unique_ptr<WallpaperDepth> m_depth;
  Signal<>::ScopedConnection m_changed;
  // Looks again while a mask waits for free memory, which nothing announces.
  Timer m_retry;
  // The wallpaper the lock editor's preview wants a mask for; empty = none.
  std::string m_editorWallpaper;
};
