#include "scripting/plugins_config.h"
#include "shell/lockscreen/lockscreen_widgets_controller.h"
#include "widgets/placed_widgets.h"
#include "widgets/plugin_setting_specs.h"

#include "config/accessibility_settings.h"
#include "core/log.h"
#include "ipc/ipc_service.h"
#include "lockscreen/lockscreen_settings.h"
#include "widgets/desktop_widget_layout.h"
#include "shell/lockscreen/lock_editor.h"
#include "shell/lockscreen/lock_screen.h"
#include "shell/lockscreen/lock_surface.h"
#include "widgets/lockscreen_login_box.h"
#include "shell/lockscreen/lockscreen_widgets_host.h"
#include "wallpaper/wallpaper_settings.h"

#include <algorithm>
#include <charconv>
#include <limits>
#include <unordered_set>

namespace {

  constexpr Logger kLog("lockscreen-widgets");
  constexpr std::string_view kLockscreenWidgetIdPrefix = "lockscreen-widget-";

  void clampOpacitySetting(GridWidgetState& widget, const std::string& key, double fallback) {
    const auto it = widget.settings.find(key);
    if (it == widget.settings.end()) {
      return;
    }
    if (const auto* doubleValue = std::get_if<double>(&it->second)) {
      widget.settings.insert_or_assign(key, std::clamp(*doubleValue, 0.0, 1.0));
      return;
    }
    if (const auto* intValue = std::get_if<std::int64_t>(&it->second)) {
      widget.settings.insert_or_assign(key, std::clamp(static_cast<double>(*intValue), 0.0, 1.0));
      return;
    }
    widget.settings.insert_or_assign(key, fallback);
  }

  void normalizeLockscreenWidgetSettings(GridWidgetState& widget) {
    clampOpacitySetting(widget, "background_opacity", 0.8);

    if (widget.type == "sticker") {
      const auto opacityIt = widget.settings.find("opacity");
      if (opacityIt == widget.settings.end()) {
        widget.settings.insert_or_assign("opacity", 1.0);
        return;
      }
      if (const auto* doubleValue = std::get_if<double>(&opacityIt->second)) {
        widget.settings.insert_or_assign("opacity", std::clamp(*doubleValue, 0.0, 1.0));
        return;
      }
      if (const auto* intValue = std::get_if<std::int64_t>(&opacityIt->second)) {
        const double clamped = std::clamp(static_cast<double>(*intValue), 0.0, 1.0);
        widget.settings.insert_or_assign("opacity", clamped);
        return;
      }
      widget.settings.insert_or_assign("opacity", 1.0);
      return;
    }

    if (widget.type != "audio_visualizer") {
      return;
    }

    widget.settings.erase("aspect_ratio"); // setting removed; drop stale key
    widget.settings.erase("min_value");
  }

  bool parseLockscreenWidgetCounter(std::string_view id, std::uint64_t& value) {
    if (!id.starts_with(kLockscreenWidgetIdPrefix)) {
      return false;
    }

    const std::string_view suffix = id.substr(kLockscreenWidgetIdPrefix.size());
    if (suffix.empty()) {
      return false;
    }

    value = 0;
    const auto* begin = suffix.data();
    const auto* end = suffix.data() + suffix.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value, 16);
    return ec == std::errc{} && ptr == end;
  }

  std::string makeLockscreenWidgetId(std::uint64_t counter) {
    return std::format("lockscreen-widget-{:016x}", counter);
  }

} // namespace

LockscreenWidgetsController::LockscreenWidgetsController() = default;

LockscreenWidgetsController::~LockscreenWidgetsController() = default;

void LockscreenWidgetsController::initialize(const LockscreenWidgetsControllerServices& services) {
  m_wayland = &services.widgets.wayland;
  m_config = services.widgets.config;
  m_lockScreen = &services.lockScreen;
  m_host = std::make_unique<LockscreenWidgetsHost>();
  m_host->initialize(services.widgets);
  m_lockEditor = std::make_unique<LockEditor>();
  m_lockEditor->initialize(
      services.widgets.wayland, m_config, services.widgets.renderContext, services.widgets.textureCache, m_lockScreen,
      services.widgets.runtime
  );
  loadSnapshotFromConfig();
  m_initialized = true;
  applyVisibility();

  if (m_config != nullptr) {
    m_config->addReloadCallback(
        [this](const ConfigChangeSet& change) {
          // The editor and a shown lock draw any setting.
          return isEditing()
              || (m_lockScreen != nullptr && m_lockScreen->isActive())
              || change.changed<LockscreenConfig>()
              || change.changed<WallpaperConfig>()
              || change.changed<AccessibilityConfig>()
              || change.changed<LockscreenWidgetsConfig>()
              || change.changed<PluginsConfig>()
              || change.changed<settings::PluginSettings>();
        },
        [this] { handleConfigReload(); }, "lockscreen-widgets"
    );
  }
}

void LockscreenWidgetsController::registerIpc(IpcService& ipc) {
  ipc.bind(noctalia::cli::msg::lockscreenWidgetsEdit, [this](const std::string&) -> std::string {
    if (m_config != nullptr && !isLockScreenEnabled(m_config->config())) {
      return "error: lock screen disabled\n";
    }
    enterEdit();
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::lockscreenWidgetsExit, [this](const std::string&) -> std::string {
    exitEdit();
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::lockscreenWidgetsToggleEdit, [this](const std::string&) -> std::string {
    if (m_config != nullptr && !isLockScreenEnabled(m_config->config())) {
      return "error: lock screen disabled\n";
    }
    toggleEdit();
    return "ok\n";
  });
}

void LockscreenWidgetsController::onLockStateChanged() {
  // The editor runs only while unlocked: a lock closes it and drops its draft.
  if (isEditing() && m_lockScreen != nullptr && m_lockScreen->isActive()) {
    exitEdit();
  }
  applyVisibility();
}

void LockscreenWidgetsController::onOutputChange() {
  if (!m_initialized || m_lockScreen == nullptr) {
    return;
  }
  if (placeSnapshot(m_snapshot, *m_wayland)) {
    saveSnapshotToConfig();
  }
  if (m_host != nullptr) {
    m_host->onOutputChange(*m_lockScreen);
  }
}

void LockscreenWidgetsController::setStreamsPaused(bool powerSaver, std::unordered_map<std::string, bool> outputPower) {
  if (m_host != nullptr) {
    m_host->setStreamsPaused(powerSaver, std::move(outputPower));
  }
}

void LockscreenWidgetsController::onSecondTick() {
  if (!m_initialized) {
    return;
  }
  if (m_host != nullptr) {
    m_host->onSecondTick();
  }
}

bool LockscreenWidgetsController::wantsSecondTicks() const {
  return m_initialized && m_host != nullptr && m_host->wantsSecondTicks();
}

void LockscreenWidgetsController::requestLayout() {
  if (m_initialized && m_lockScreen != nullptr) {
    m_lockScreen->requestLayout();
  }
}

void LockscreenWidgetsController::requestRedraw() {
  if (m_initialized && m_lockScreen != nullptr) {
    m_lockScreen->forEachSurface([](LockSurface& surface) { surface.requestRedraw(); });
  }
}

void LockscreenWidgetsController::enterEdit() { openEdit(std::nullopt, false); }

void LockscreenWidgetsController::enterEditFromDesktop(std::optional<editor::Tab> tab) { openEdit(tab, true); }

void LockscreenWidgetsController::setShowDesktopCallback(std::function<void(std::optional<editor::Tab>)> callback) {
  if (m_lockEditor != nullptr) {
    m_lockEditor->setDesktopCallback(std::move(callback));
  }
}

void LockscreenWidgetsController::openEdit(std::optional<editor::Tab> tab, bool fromDesktop) {
  if (!m_initialized || isEditing() || m_lockScreen == nullptr || m_lockScreen->isActive()) {
    return;
  }
  if (m_config != nullptr && !isLockScreenEnabled(m_config->config())) {
    return;
  }
  m_lockEditor->open(tab, fromDesktop);
}

void LockscreenWidgetsController::exitEdit() {
  if (isEditing()) {
    m_lockEditor->close();
  }
}

void LockscreenWidgetsController::toggleEdit() {
  if (isEditing()) {
    exitEdit();
  } else {
    enterEdit();
  }
}

std::optional<LayerPopupParentContext>
LockscreenWidgetsController::popupParentContextForSurface(Surface* surface) const {
  return m_lockEditor != nullptr ? m_lockEditor->popupParentContextForSurface(surface) : std::nullopt;
}

bool LockscreenWidgetsController::isEditing() const noexcept {
  return m_lockEditor != nullptr && m_lockEditor->isOpen();
}

bool LockscreenWidgetsController::onPointerEvent(const PointerEvent& event) {
  return isEditing() && m_lockEditor->onPointerEvent(event);
}

void LockscreenWidgetsController::onKeyboardEvent(const KeyboardEvent& event) {
  if (isEditing()) {
    m_lockEditor->onKeyboardEvent(event);
  }
}

void LockscreenWidgetsController::loadSnapshotFromConfig() {
  if (m_config == nullptr) {
    m_snapshot = LockscreenWidgetsSnapshot{};
    return;
  }
  m_snapshot = m_config->config().features.get<LockscreenWidgetsConfig>();
  // Saving drops a box of the shell's own that is still stored.
  const bool storedOwn = std::ranges::any_of(m_snapshot.widgets, lockscreen_login_box::isAsMade);
  if (placeSnapshot(m_snapshot, *m_wayland) || storedOwn) {
    saveSnapshotToConfig();
  }
}

void LockscreenWidgetsController::saveSnapshotToConfig() {
  if (m_config == nullptr) {
    return;
  }
  LockscreenWidgetsConfig stored = m_snapshot;
  stored.schemaVersion = kDesktopWidgetsSchemaVersion;
  std::erase_if(stored.widgets, lockscreen_login_box::isAsMade);
  widgets::setLockscreenWidgetsState(*m_config, stored);
}

void LockscreenWidgetsController::applyVisibility() {
  if (!m_initialized || m_host == nullptr || m_config == nullptr || m_lockScreen == nullptr) {
    return;
  }

  // The lock process draws its own lock; the shell's helper would only cost a process.
  if (!m_lockScreen->isActive() || m_lockScreen->remote()) {
    m_host->hide();
    return;
  }

  // With widgets off the host still plays a video or shader wallpaper.
  const bool enabled = m_config->config().features.get<LockscreenWidgetsConfig>().enabled;
  m_host->show(enabled ? m_snapshot : LockscreenWidgetsSnapshot{}, *m_lockScreen);
}

void LockscreenWidgetsController::handleConfigReload() {
  if (!m_initialized) {
    return;
  }

  loadSnapshotFromConfig();
  if (m_host != nullptr && m_lockScreen != nullptr) {
    const bool enabled = m_config == nullptr || m_config->config().features.get<LockscreenWidgetsConfig>().enabled;
    m_host->rebuild(enabled ? m_snapshot : LockscreenWidgetsSnapshot{}, *m_lockScreen);
    // Plugin-level settings live in [plugin_settings], outside the widget snapshot, so
    // the host's instance diff cannot see them change.
    if (m_config != nullptr
        && (m_config->lastChange().features.changed<PluginsConfig>()
            || m_config->lastChange().features.changed<settings::PluginSettings>())) {
      m_host->reloadPluginWidgets(*m_lockScreen);
    }
    m_lockScreen->requestLayout();
  }
  applyVisibility();
}

LockscreenWidgetsSnapshot
LockscreenWidgetsController::lockSnapshot(const LockscreenWidgetsConfig& config, const WaylandConnection& wayland) {
  if (!config.enabled) {
    return {};
  }
  LockscreenWidgetsSnapshot snapshot = config;
  (void)placeSnapshot(snapshot, wayland);
  return snapshot;
}

bool LockscreenWidgetsController::placeSnapshot(
    LockscreenWidgetsSnapshot& snapshot, const WaylandConnection& wayland
) {
  // The shell's own boxes are made again for the screen as it is, never moved.
  std::erase_if(snapshot.widgets, lockscreen_login_box::isAsMade);
  // The login box clamps its position while normalizing, so persisted coordinates are rebased first.
  const bool moved = lockscreen_login_box::rebase(snapshot.widgets, wayland.outputs());
  normalizeSnapshot(snapshot, wayland);
  return moved;
}

void LockscreenWidgetsController::normalizeSnapshot(
    LockscreenWidgetsSnapshot& snapshot, const WaylandConnection& wayland
) {
  lockscreen_login_box::ensureWidgets(snapshot.widgets, wayland.outputs());

  std::uint64_t maxCounter = 0;
  for (const auto& widget : snapshot.widgets) {
    if (lockscreen_login_box::isLoginBoxWidget(widget)) {
      continue;
    }
    std::uint64_t counter = 0;
    if (parseLockscreenWidgetCounter(widget.id, counter)) {
      maxCounter = std::max(maxCounter, counter);
    }
  }

  std::unordered_set<std::string> seenIds;
  for (auto& widget : snapshot.widgets) {
    if (lockscreen_login_box::isLoginBoxWidget(widget)) {
      lockscreen_login_box::normalizeSettings(widget.settings);
      seenIds.insert(widget.id);
      continue;
    }

    normalizeLockscreenWidgetSettings(widget);

    if (widget.id.empty() || seenIds.contains(widget.id)) {
      const std::uint64_t nextCounter =
          maxCounter == std::numeric_limits<std::uint64_t>::max() ? maxCounter : (maxCounter + 1);
      maxCounter = nextCounter;
      widget.id = makeLockscreenWidgetId(nextCounter);
    }
    seenIds.insert(widget.id);

    if (widget.outputName.empty()) {
      const WaylandOutput* output = desktop_widgets::resolveEffectiveOutput(wayland, widget.outputName);
      if (output != nullptr) {
        widget.outputName = desktop_widgets::outputKey(*output);
      }
      continue;
    }

    if (desktop_widgets::selectOutput(wayland.outputs(), widget.outputName).ambiguous) {
      kLog.warn(
          "widget {} output selector '{}' matches multiple monitors; use a unique description or serial", widget.id,
          widget.outputName
      );
    }
  }
}

void LockscreenWidgetsController::setLockEditorOpenChangedCallback(std::function<void(bool)> callback) {
  if (m_lockEditor != nullptr) {
    m_lockEditor->setOpenChangedCallback(std::move(callback));
  }
}

void LockscreenWidgetsController::setLockEditorDepthCallback(std::function<void(const std::string&)> callback) {
  if (m_lockEditor != nullptr) {
    m_lockEditor->setDepthWallpaperCallback(std::move(callback));
  }
}

void LockscreenWidgetsController::setDepthStatus(
    std::function<std::optional<WallpaperDepth::Status>(const std::string& picture)> status
) {
  if (m_lockEditor != nullptr) {
    m_lockEditor->setDepthStatus(std::move(status));
  }
}

void LockscreenWidgetsController::setKeyboardPlace(std::function<std::optional<InputRect>(wl_output*)> place) {
  if (m_lockEditor != nullptr) {
    m_lockEditor->setKeyboardPlace(std::move(place));
  }
}

void LockscreenWidgetsController::onKeyboardMoved() {
  if (m_lockEditor != nullptr) {
    m_lockEditor->onKeyboardMoved();
  }
}

void LockscreenWidgetsController::onDepthMasksChanged() {
  if (m_lockEditor != nullptr) {
    m_lockEditor->onDepthMasksChanged();
  }
}
