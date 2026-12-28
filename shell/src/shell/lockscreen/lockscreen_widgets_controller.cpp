#include "scripting/plugins_config.h"
#include "shell/lockscreen/lockscreen_widgets_controller.h"
#include "widgets/placed_widgets.h"
#include "widgets/plugin_setting_specs.h"

#include "config/accessibility_settings.h"
#include "core/log.h"
#include "ipc/ipc_service.h"
#include "lockscreen/lockscreen_settings.h"
#include "shell/bar/bar.h"
#include "widgets/desktop_widget_layout.h"
#include "shell/desktop/desktop_widgets_controller.h"
#include "shell/desktop/editor/desktop_widgets_editor.h"
#include "shell/desktop/editor/desktop_widgets_editor_types.h"
#include "shell/dock/dock.h"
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

  void clampOpacitySetting(DesktopWidgetState& widget, const std::string& key, double fallback) {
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

  void normalizeLockscreenWidgetSettings(DesktopWidgetState& widget) {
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
  m_bar = &services.bar;
  m_dock = &services.dock;
  m_desktopWidgets = services.desktopWidgets;
  m_renderContext = services.widgets.renderContext;
  m_host = std::make_unique<LockscreenWidgetsHost>();
  m_host->initialize(services.widgets);
  m_editor = std::make_unique<DesktopWidgetsEditor>(DesktopWidgetsEditorProfile::lockscreen());
  m_editor->initialize(services.widgets);
  m_editor->setExitRequestedCallback([this] { exitEdit(); });
  m_lockEditor = std::make_unique<LockEditor>();
  m_lockEditor->initialize(
      services.widgets.wayland, m_config, m_renderContext, services.widgets.textureCache, m_lockScreen,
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
  // The editors run only while unlocked: a lock closes them (the old editor keeps its edits, LockEditor drops its draft).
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
  if (isEditing()) {
    m_editor->onOutputChange();
  } else if (m_host != nullptr) {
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
  if (isEditing()) {
    m_editor->onSecondTick();
  } else if (m_host != nullptr) {
    m_host->onSecondTick();
  }
}

bool LockscreenWidgetsController::wantsSecondTicks() const {
  if (!m_initialized) {
    return false;
  }
  if (isEditing()) {
    return true;
  }
  return m_host != nullptr && m_host->wantsSecondTicks();
}

void LockscreenWidgetsController::requestLayout() {
  if (!m_initialized) {
    return;
  }
  if (isEditing()) {
    m_editor->requestLayout();
  } else if (m_lockScreen != nullptr) {
    m_lockScreen->requestLayout();
  }
}

void LockscreenWidgetsController::requestRedraw() {
  if (!m_initialized) {
    return;
  }
  if (isEditing()) {
    m_editor->requestRedraw();
  } else if (m_lockScreen != nullptr) {
    m_lockScreen->forEachSurface([](LockSurface& surface) { surface.requestRedraw(); });
  }
}

void LockscreenWidgetsController::enterEdit() {
  if (!m_initialized || m_editor == nullptr || m_host == nullptr || isEditing() || m_lockScreen == nullptr) {
    return;
  }
  if (m_config != nullptr && !isLockScreenEnabled(m_config->config())) {
    return;
  }
  if (m_lockScreen->isActive()) {
    return;
  }
  if (m_lockEditor != nullptr) {
    m_lockEditor->open();
    return;
  }
  if (m_config != nullptr && !m_config->config().features.get<LockscreenWidgetsConfig>().enabled) {
    LockscreenWidgetsConfig enabled = m_config->config().features.get<LockscreenWidgetsConfig>();
    enabled.enabled = true;
    if (widgets::setLockscreenWidgetsState(*m_config, enabled)) {
      m_snapshot = enabled;
    }
  }
  if (m_desktopWidgets != nullptr) {
    if (m_desktopWidgets->isEditing()) {
      m_desktopWidgets->exitEdit();
    } else {
      m_desktopWidgets->suppressDisplay();
    }
  }
  if (m_bar != nullptr) {
    m_bar->suppressDisplay();
  }
  if (m_dock != nullptr) {
    m_dock->suppressDisplay();
  }
  if (m_onEnterEdit) {
    m_onEnterEdit();
  }
  m_editor->open(toDesktopWidgetsEditorSnapshot(m_snapshot));
  m_host->hide();
}

void LockscreenWidgetsController::exitEdit() {
  if (m_lockEditor != nullptr && m_lockEditor->isOpen()) {
    m_lockEditor->close();
    return;
  }
  if (!isEditing() || m_editor == nullptr || m_lockScreen == nullptr) {
    return;
  }

  m_snapshot = fromDesktopWidgetsEditorSnapshot(m_editor->snapshot());
  normalizeSnapshot(m_snapshot, *m_wayland);
  m_placementMapper.rebaseForCurrentOutputs(m_wayland->outputs(), m_snapshot.widgets);
  applyVisibility();
  (void)m_editor->close();
  saveSnapshotToConfig();
  if (m_desktopWidgets != nullptr) {
    m_desktopWidgets->unsuppressDisplay();
  }
  if (m_bar != nullptr) {
    m_bar->unsuppressDisplay();
  }
  if (m_dock != nullptr) {
    m_dock->unsuppressDisplay();
  }
  if (m_onExitEdit) {
    m_onExitEdit();
  }
}

void LockscreenWidgetsController::setOnEnterEditCallback(std::function<void()> callback) {
  m_onEnterEdit = std::move(callback);
}

void LockscreenWidgetsController::setOnExitEditCallback(std::function<void()> callback) {
  m_onExitEdit = std::move(callback);
}

void LockscreenWidgetsController::toggleEdit() {
  if (isEditing()) {
    exitEdit();
  } else {
    enterEdit();
  }
}

bool LockscreenWidgetsController::isEditing() const noexcept {
  return (m_lockEditor != nullptr && m_lockEditor->isOpen()) || (m_editor != nullptr && m_editor->isOpen());
}

std::optional<LayerPopupParentContext>
LockscreenWidgetsController::popupParentContextForSurface(Surface* surface) const {
  if (!isEditing() || m_editor == nullptr) {
    return std::nullopt;
  }
  return m_editor->popupParentContextForSurface(surface);
}

std::optional<LayerPopupParentContext> LockscreenWidgetsController::fallbackPopupParentContext() const {
  if (!isEditing() || m_editor == nullptr) {
    return std::nullopt;
  }
  return m_editor->fallbackPopupParentContext();
}

bool LockscreenWidgetsController::onPointerEvent(const PointerEvent& event) {
  if (m_lockEditor != nullptr && m_lockEditor->isOpen()) {
    return m_lockEditor->onPointerEvent(event);
  }
  if (isEditing() && m_editor != nullptr) {
    return m_editor->onPointerEvent(event);
  }
  return false;
}

void LockscreenWidgetsController::onKeyboardEvent(const KeyboardEvent& event) {
  if (m_lockEditor != nullptr && m_lockEditor->isOpen()) {
    m_lockEditor->onKeyboardEvent(event);
    return;
  }
  if (!isEditing() || m_editor == nullptr) {
    return;
  }
  m_editor->onKeyboardEvent(event);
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
  std::erase_if(stored.widgets, lockscreen_login_box::isAsMade);
  widgets::setLockscreenWidgetsState(*m_config, stored);
}

void LockscreenWidgetsController::applyVisibility() {
  if (!m_initialized || m_host == nullptr || m_config == nullptr || m_lockScreen == nullptr) {
    return;
  }

  if (!isLockScreenEnabled(m_config->config()) && !m_lockScreen->isActive()) {
    if (isEditing() && m_editor != nullptr) {
      m_snapshot = fromDesktopWidgetsEditorSnapshot(m_editor->close());
      saveSnapshotToConfig();
    }
    m_host->hide();
    return;
  }

  const bool enabled = m_config->config().features.get<LockscreenWidgetsConfig>().enabled;
  if (!enabled && isEditing() && m_editor != nullptr) {
    m_snapshot = fromDesktopWidgetsEditorSnapshot(m_editor->close());
    saveSnapshotToConfig();
  }

  if (isEditing()) {
    return;
  }

  // The lock process draws its own lock; the shell's helper would only cost a process.
  if (!m_lockScreen->isActive() || m_lockScreen->remote()) {
    m_host->hide();
    return;
  }

  // With widgets off the host still plays a video or shader wallpaper.
  m_host->show(enabled ? m_snapshot : LockscreenWidgetsSnapshot{}, *m_lockScreen);
}

void LockscreenWidgetsController::handleConfigReload() {
  if (!m_initialized) {
    return;
  }

  if (!isEditing()) {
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
  } else if (m_editor != nullptr) {
    m_editor->requestLayout();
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
  const desktop_widgets::PlacementMapper mapper;
  const bool moved = mapper.remapForOutputChange(wayland.outputs(), snapshot.widgets);
  normalizeSnapshot(snapshot, wayland);
  return mapper.remapForOutputChange(wayland.outputs(), snapshot.widgets) || moved;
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

void LockscreenWidgetsController::onDepthMasksChanged() {
  if (m_lockEditor != nullptr) {
    m_lockEditor->onDepthMasksChanged();
  }
}
