#include "app/modules/wallpaper_depth_module.h"

#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/theme_settings.h"
#include "core/log.h"
#include "core/process/async_process_manager.h"
#include "dbus/power/power_profiles_service.h"
#include "lockscreen/lockscreen_settings.h"
#include "shell/auth/clock_style.h"
#include "system/system_monitor_service.h"
#include "ui/style.h"
#include "wallpaper/wallpaper_settings.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <system_error>
#include <utility>

namespace {
  constexpr Logger kLog("app");

  // Installed by the andromeda-depth package and its model.
  constexpr const char* kDepthHelper = "/usr/lib/andromeda/andromeda-depth";
  constexpr const char* kDepthModel = "/usr/share/andromeda/depth/depth-anything-v2-small-q7.onnx";
  constexpr std::uint64_t kDepthMinAvailableKb = 1024ULL * 1024;
} // namespace

WallpaperDepthModule::WallpaperDepthModule(ConfigService& config, const WaylandConnection& wayland, Hooks hooks)
    : m_config(config), m_wayland(wayland), m_hooks(std::move(hooks)) {}

void WallpaperDepthModule::start(const Config& /*config*/) {
  const std::filesystem::path cacheDir = WallpaperDepth::defaultCacheDir();
  std::error_code ec;
  if (cacheDir.empty()
      || !std::filesystem::is_regular_file(kDepthHelper, ec)
      || !std::filesystem::is_regular_file(kDepthModel, ec)) {
    kLog.info("no wallpaper depth: needs {}, {} and a cache directory", kDepthHelper, kDepthModel);
    return;
  }
  m_depth = std::make_unique<WallpaperDepth>(
      kDepthHelper, kDepthModel, cacheDir,
      [](const std::vector<std::string>& args, process::RunCallbacks callbacks, process::RunOptions options) {
        return process::AsyncProcessManager::instance().start(args, std::move(callbacks), std::move(options));
      },
      [this] {
        if (const PowerProfilesService* profiles = m_hooks.powerProfiles();
            profiles != nullptr && profiles->powerSaverActive()) {
          return false;
        }
        const auto available = SystemMonitorService::availableMemoryKb();
        return available.has_value() && *available >= kDepthMinAvailableKb;
      }
  );
  m_changed = m_depth->changed().connect([this] { m_hooks.masksChanged(); });
  m_hooks.listen([this] { sync(); }, [this](const std::string& path) {
    m_editorWallpaper = path;
    sync();
  });
  m_config.addReloadCallback(
      // Accessibility and theme decide reduced transparency.
      [](const ConfigChangeSet& change) {
        return change.changed<LockscreenConfig>()
            || change.changed<WallpaperConfig>()
            || change.changed<AccessibilityConfig>()
            || change.changed<ThemeConfig>();
      },
      [this] { sync(); }, "wallpaper-depth"
  );
  sync();
}

void WallpaperDepthModule::stop() {
  m_changed.disconnect();
  m_depth.reset();
}

void WallpaperDepthModule::sync() {
  if (m_depth == nullptr) {
    return;
  }
  std::vector<std::string> paths;
  const LockscreenConfig& lock = lockscreenSettings(m_config.config());
  const ClockLayout clock = clockStyleById(lock.clockStyle).layout;
  if (isLockScreenEnabled(m_config.config())
      && lock.theme != "ryoku"
      && lock.clockMaterial == "glass"
      && clock != ClockLayout::Analog
      && clock != ClockLayout::Orbit
      && !Style::reduceTransparency()) {
    for (const auto& output : m_wayland.outputs()) {
      if (std::string path = m_hooks.lockPicture(output.connectorName); !path.empty()) {
        paths.push_back(std::move(path));
      }
    }
  }
  if (!m_editorWallpaper.empty()) {
    paths.push_back(m_editorWallpaper);
  }
  std::ranges::move(m_hooks.desktopPictures(), std::back_inserter(paths));
  const bool wanted = !paths.empty();
  m_depth->setWallpapers(std::move(paths));
  m_depth->setWanted(wanted);
}

void WallpaperDepthModule::allowedChanged() {
  if (m_depth != nullptr) {
    m_depth->allowedChanged();
  }
}
