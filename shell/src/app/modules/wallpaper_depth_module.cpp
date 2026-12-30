#include "app/modules/wallpaper_depth_module.h"

#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/theme_settings.h"
#include "core/log.h"
#include "core/process/async_process_manager.h"
#include "lockscreen/lockscreen_settings.h"
#include "shell/auth/clock_style.h"
#include "shell/desktop/clock_model.h"
#include "system/system_monitor_service.h"
#include "ui/style.h"
#include "wallpaper/wallpaper_settings.h"
#include "widgets/placed_widgets.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <chrono>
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
  constexpr std::chrono::seconds kMemoryRetry{30};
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
      [] {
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
            || change.changed<LockscreenWidgetsConfig>()
            || change.changed<WallpaperConfig>()
            || change.changed<AccessibilityConfig>()
            || change.changed<ThemeConfig>();
      },
      [this] { sync(); }, "wallpaper-depth"
  );
  sync();
}

void WallpaperDepthModule::stop() {
  m_retry.stop();
  m_changed.disconnect();
  m_depth.reset();
}

void WallpaperDepthModule::sync() {
  if (m_depth == nullptr) {
    return;
  }
  std::vector<std::string> paths;
  const LockscreenConfig& lock = lockscreenSettings(m_config.config());
  const ClockStyle& clock = clockStyleById(lock.clockStyle);
  const bool clockStands = lock.clockDepth
      && (lock.clockMaterial == "glass" ? clock.layout != ClockLayout::Analog && clock.layout != ClockLayout::Orbit
                                        : clock.inkIsDigits());
  // A text of the user's own on it.
  const auto& placed = m_config.config().features.get<LockscreenWidgetsConfig>().widgets;
  const bool textStands = showsPlacedWidgets(lock) && std::ranges::any_of(placed, [](const DesktopWidgetState& widget) {
    return widget.enabled && widget.type == desktop_clock::kWordsType
        && desktop_clock::settingsFrom(widget.type, widget.settings).behind;
  });
  if (isLockScreenEnabled(m_config.config())
      && lock.theme != "ryoku"
      && (clockStands || textStands)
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
  if (wanted && !m_retry.active()) {
    m_retry.startRepeating(kMemoryRetry, [this] {
      if (!m_depth->waiting()) {
        m_retry.stop();
        return;
      }
      m_depth->allowedChanged();
    });
  }
}

std::optional<WallpaperDepth::Status> WallpaperDepthModule::status(const std::string& picture) const {
  return m_depth != nullptr ? std::optional(m_depth->status(picture)) : std::nullopt;
}
