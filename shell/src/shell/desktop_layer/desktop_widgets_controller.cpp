#include "scripting/plugins_config.h"
#include "shell/desktop_layer/desktop_widgets_controller.h"
#include "widgets/placed_widgets.h"
#include "widgets/plugin_setting_specs.h"

#include "calendar/calendar_settings.h"
#include "compositors/compositor_detect.h"
#include "compositors/compositor_platform.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "config/shadow_settings.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "design_tokens.h"
#include "i18n/i18n.h"
#include "ipc/ipc_service.h"
#include "notification/notification_manager.h"
#include "notification/notifications.h"
#include "render/render_target.h"
#include "shell/desktop/clock_model.h"
#include "shell/desktop_layer/desktop_widgets_host.h"
#include "shell/desktop_layer/edit/widget_catalogue.h"
#include "shell/desktop_layer/edit/widget_menu.h"
#include "shell/desktop_layer/edit/widget_style.h"
#include "shell/desktop/glass_clock_widget.h"
#include "time/time_format.h"
#include "tokens/menu.h"
#include "ui/controls/context_menu_popup.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_settings.h"
#include "wayland/wayland_connection.h"
#include "widgets/desktop_widget_layout.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <utility>

namespace {

  constexpr Logger kLog("desktop-mask");
  constexpr Logger kLayoutLog("desktop-widgets");

  template <typename Widget> void clampOpacitySetting(Widget& widget, const std::string& key, double fallback) {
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

  template <typename Widget> void normalizeDesktopWidgetSettings(Widget& widget) {
    clampOpacitySetting(widget, "background_opacity", 0.8);

    if (widget.type == "sticker" || widget.type == "label") {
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

  // Grid and enabled changes leave the layout as it is.
  bool sameWidgets(const DesktopWidgetsConfig& a, const DesktopWidgetsConfig& b) {
    return a.schemaVersion == b.schemaVersion && a.widgets == b.widgets;
  }

} // namespace

DesktopWidgetsController::DesktopWidgetsController() = default;

DesktopWidgetsController::~DesktopWidgetsController() {
  if (m_host != nullptr) {
    m_host->setHandling({}); // its surfaces go after the menu that they would close
  }
}

void DesktopWidgetsController::initialize(const DesktopWidgetsControllerServices& services) {
  m_wayland = &services.widgets.wayland;
  m_config = services.widgets.config;
  m_closeLockEditor = services.closeLockEditor;
  m_notice = services.notice;
  m_renderContext = services.widgets.renderContext;
  m_platform = services.widgets.runtime.platform;
  m_host = std::make_unique<DesktopWidgetsHost>();
  m_host->initialize(services.widgets);
  m_host->setWidgetSettingWriter([this](const std::string& id, const std::string& key, WidgetSettingValue value) {
    writeWidgetSetting(id, key, std::move(value));
  });
  m_host->setHandling({
      .preview = [this](const std::string& id, const std::string& screen, float x, float y) {
        return m_layout.readOnly() ? std::nullopt : m_layout.previewMove(id, screen, x, y);
      },
      .drop = [this](const std::string& id, const std::string& screen, float x, float y) {
        moveWidget(id, screen, x, y);
      },
      .menu = [this](const DesktopWidgetMenuRequest& request) { openWidgetMenu(request); },
      .surfaceGone = [this](const LayerSurface& surface) {
        if (m_menu != nullptr && m_menuSurface == &surface) {
          m_menuSurface = nullptr;
          m_menu->close();
        }
      },
  });
  if (m_renderContext != nullptr) {
    m_overlay = std::make_unique<WidgetEditOverlay>(
        WidgetEditOverlay::Services{
            .wayland = *m_wayland,
            .renderContext = *m_renderContext,
            .config = m_config,
            .wallpaper = services.widgets.wallpaper,
            .host = *m_host,
            .layout = m_layout,
        },
        WidgetEditOverlay::Actions{
            .save = [this] { return saveLayout(true, m_requested.grid); },
            .ended = [this] {
              if (m_onExitEdit) {
                m_onExitEdit();
              }
            },
            .showLockScreen = [this](std::optional<editor::Tab> tab) {
              if (m_showLockScreen) {
                m_showLockScreen(tab);
              }
            },
            .shown = [this] {
              if (m_onEditShown) {
                m_onEditShown();
              }
            },
        }
    );
  }
  m_uiScale = uiScale();
  m_layout.setOwnSize(
      [this](
          GridWidgetState& widget, const desktop_widgets::LayoutScreen& screen, const desktop_widgets::WidgetBox& box
      ) { return clockSize(widget, screen, box); },
      [this](
          GridWidgetState& widget, const desktop_widgets::LayoutScreen& screen, const desktop_widgets::WidgetBox& box
      ) { fitClock(widget, screen, box); }
  );
  m_layout.setFitShape(desktop_edit::fitShape);
  loadFromConfig();
  m_initialized = true;
  if (m_config != nullptr) {
    m_lastEnabled = m_config->config().features.get<DesktopWidgetsConfig>().enabled;
  }
  applyVisibility();

  if (m_config != nullptr) {
    m_config->addReloadCallback(
        [this](const ConfigChangeSet& change) {
          // A mask is dropped when its output's wallpaper path changes, which is not part of the config.
          return !m_wallpaperMasks.empty()
              || change.changed<WallpaperConfig>()
              || change.changed<CalendarConfig>()
              || change.changed<AccessibilityConfig>()
              || change.changed<DesktopWidgetsConfig>()
              || change.changed<PluginsConfig>()
              || change.changed<settings::PluginSettings>();
        },
        [this] { handleConfigReload(); }, "desktop-widgets"
    );
    m_config->addSaveFailedCallback(m_alive, [this] { onSaveFailed(); });
  }
  if (m_platform != nullptr) {
    m_platform->setOutputWorkAreaChangeCallback([this, alive = std::weak_ptr<int>(m_alive)] {
      if (!alive.expired()) {
        scheduleRelayout();
      }
    });
  }
  scheduleRelayout();
}

void DesktopWidgetsController::registerIpc(IpcService& ipc) {
  ipc.bind(noctalia::cli::msg::desktopWidgetsEdit, [this](const std::string&) -> std::string {
    enterEdit();
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::desktopWidgetsExit, [this](const std::string&) -> std::string {
    exitEdit();
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::desktopWidgetsToggleEdit, [this](const std::string&) -> std::string {
    toggleEdit();
    return "ok\n";
  });

  // Ephemeral runtime show/hide override layered on top of the saved `desktop_widgets.enabled`
  // setting (bidirectional version of bar-show/bar-hide/bar-toggle). These never touch overrides.toml
  // -- they flip a runtime override that resets on restart -- so a peek-desktop keybind can reveal
  // widgets on demand without rewriting the user's saved preference on every keypress. `show` is a
  // force-show: it reveals widgets even when the saved setting is disabled, so an opt-in workflow
  // (saved default off, revealed only on demand) works without persisting transient state.
  ipc.bind(noctalia::cli::msg::desktopWidgetsShow, [this](const std::string&) -> std::string {
    setRuntimeVisibility(RuntimeVisibility::ForceShown);
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::desktopWidgetsHide, [this](const std::string&) -> std::string {
    setRuntimeVisibility(RuntimeVisibility::ForceHidden);
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::desktopWidgetsToggle, [this](const std::string&) -> std::string {
    toggleRuntimeVisibility();
    return isEffectivelyVisible() ? "shown\n" : "hidden\n";
  });
}

bool DesktopWidgetsController::runtimeWantsVisible() const noexcept {
  switch (m_runtimeVisibility) {
  case RuntimeVisibility::ForceShown:
    return true;
  case RuntimeVisibility::ForceHidden:
    return false;
  case RuntimeVisibility::FollowConfig:
    return m_config != nullptr && m_config->config().features.get<DesktopWidgetsConfig>().enabled;
  }
  return false;
}

void DesktopWidgetsController::setRuntimeVisibility(RuntimeVisibility visibility) {
  if (m_runtimeVisibility == visibility) {
    return;
  }
  m_runtimeVisibility = visibility;
  applyVisibility();
}

void DesktopWidgetsController::toggleRuntimeVisibility() {
  setRuntimeVisibility(isEffectivelyVisible() ? RuntimeVisibility::ForceHidden : RuntimeVisibility::ForceShown);
}

bool DesktopWidgetsController::isEffectivelyVisible() const noexcept {
  return m_initialized && runtimeWantsVisible();
}

void DesktopWidgetsController::setWallpaperMask(
    std::uint64_t ownerId, const std::string& outputName, std::optional<OutputWallpaperMask> mask
) {
  if (ownerId == 0 || outputName.empty()) {
    kLog.warn("rejected wallpaper mask with missing owner or output");
    return;
  }

  const auto existing = m_wallpaperMasks.find(outputName);
  if (!mask.has_value()) {
    if (existing != m_wallpaperMasks.end() && existing->second.ownerId == ownerId) {
      m_wallpaperMasks.erase(existing);
      syncWallpaperMasks();
    }
    return;
  }

  if (mask->path.empty() || mask->wallpaperPath.empty()) {
    kLog.warn("rejected incomplete wallpaper mask for {}", outputName);
    return;
  }
  if (existing != m_wallpaperMasks.end() && existing->second.ownerId != ownerId) {
    kLog.warn("output {} already has a wallpaper mask owner", outputName);
    return;
  }
  if (m_wayland == nullptr || desktop_widgets::findOutputByKey(*m_wayland, outputName) == nullptr) {
    kLog.warn("rejected wallpaper mask for unknown output {}", outputName);
    return;
  }
  if (m_config == nullptr || wallpaperChoices(*m_config).getWallpaperPath(outputName) != mask->wallpaperPath) {
    kLog.warn("rejected wallpaper mask for stale wallpaper on {}", outputName);
    return;
  }

  mask->ownerId = ownerId;
  m_wallpaperMasks.insert_or_assign(outputName, std::move(*mask));
  syncWallpaperMasks();
}

void DesktopWidgetsController::clearWallpaperMasks(std::uint64_t ownerId) {
  if (ownerId == 0) {
    return;
  }
  const auto removed =
      std::erase_if(m_wallpaperMasks, [ownerId](const auto& item) { return item.second.ownerId == ownerId; });
  if (removed != 0) {
    syncWallpaperMasks();
  }
}

void DesktopWidgetsController::syncWallpaperMasks() {
  if (m_host != nullptr) {
    m_host->setWallpaperMasks(m_wallpaperMasks);
  }
}

void DesktopWidgetsController::pruneWallpaperMasks() {
  if (m_config == nullptr) {
    m_wallpaperMasks.clear();
    syncWallpaperMasks();
    return;
  }
  const auto removed = std::erase_if(m_wallpaperMasks, [this](const auto& item) {
    return wallpaperChoices(*m_config).getWallpaperPath(item.first) != item.second.wallpaperPath;
  });
  if (removed != 0) {
    syncWallpaperMasks();
  }
}

void DesktopWidgetsController::restack() {
  if (m_host != nullptr && !isEditing()) {
    m_host->restack();
  }
}

void DesktopWidgetsController::onOutputChange() {
  if (!m_initialized) {
    return;
  }
  pruneWallpaperMasks();
  if (isEditing()) {
    // Told before the layout drops them: a drag goes back from where it started.
    for (const auto& screen : std::vector(m_layout.screens().begin(), m_layout.screens().end())) {
      if (desktop_widgets::findOutputByKey(*m_wayland, screen.key) == nullptr) {
        m_overlay->screenRemoved(screen.key);
      }
    }
  }
  if (m_host != nullptr) {
    m_host->onOutputChange();
  }
  requestWorkAreas();
  scheduleRelayout();
}

void DesktopWidgetsController::onSecondTick() {
  if (!m_initialized || m_host == nullptr) {
    return;
  }
  m_host->onSecondTick();
}

bool DesktopWidgetsController::wantsSecondTicks() const {
  return m_initialized && m_host != nullptr && m_host->wantsSecondTicks();
}

void DesktopWidgetsController::requestUpdate() {
  if (!m_initialized || m_host == nullptr) {
    return;
  }
  m_host->requestUpdate();
}

void DesktopWidgetsController::requestLayout() {
  if (!m_initialized || m_host == nullptr) {
    return;
  }
  m_host->requestLayout();
  if (isEditing()) {
    m_overlay->requestLayout();
  }
}

void DesktopWidgetsController::requestRedraw() {
  if (!m_initialized || m_host == nullptr) {
    return;
  }
  m_host->requestRedraw();
  if (isEditing()) {
    m_overlay->requestLayout();
  }
}

void DesktopWidgetsController::enterEdit() {
  if (!m_initialized || m_overlay == nullptr || m_host == nullptr || m_sessionLocked || isEditing()) {
    return;
  }
  if (m_closeLockEditor) {
    m_closeLockEditor();
  }
  openEdit(editor::Tab::Widgets, false);
}

void DesktopWidgetsController::enterEditFromLockScreen(std::optional<editor::Tab> tab) {
  if (m_initialized && m_overlay != nullptr && m_host != nullptr && !m_sessionLocked) {
    openEdit(tab, true);
  }
}

void DesktopWidgetsController::openEdit(std::optional<editor::Tab> tab, bool fromLockScreen) {
  if (m_config != nullptr && !m_config->config().features.get<DesktopWidgetsConfig>().enabled) {
    return;
  }
  // Editing needs them on screen.
  if (m_runtimeVisibility == RuntimeVisibility::ForceHidden) {
    setRuntimeVisibility(RuntimeVisibility::FollowConfig);
  }
  const bool wasEditing = isEditing();
  m_overlay->enter(editScreens(), tab, fromLockScreen);
  if (m_onEnterEdit && !wasEditing) {
    m_onEnterEdit();
  }
}

void DesktopWidgetsController::exitEdit() {
  if (isEditing()) {
    m_overlay->done();
  }
}

void DesktopWidgetsController::setSessionLocked(bool locked) {
  m_sessionLocked = locked;
  if (locked && isEditing()) {
    m_overlay->locked();
  }
}

void DesktopWidgetsController::toggleEdit() {
  if (isEditing()) {
    exitEdit();
  } else {
    enterEdit();
  }
}

void DesktopWidgetsController::setOnEnterEditCallback(std::function<void()> callback) {
  m_onEnterEdit = std::move(callback);
}

void DesktopWidgetsController::setOnExitEditCallback(std::function<void()> callback) {
  m_onExitEdit = std::move(callback);
}

void DesktopWidgetsController::setShowLockScreenCallback(std::function<void(std::optional<editor::Tab>)> callback) {
  m_showLockScreen = std::move(callback);
}

void DesktopWidgetsController::setEditShownCallback(std::function<void()> callback) {
  m_onEditShown = std::move(callback);
}

bool DesktopWidgetsController::isEditing() const noexcept { return m_overlay != nullptr && m_overlay->isOpen(); }

void DesktopWidgetsController::writeWidgetSetting(
    const std::string& id, const std::string& key, WidgetSettingValue value
) {
  if (m_layout.readOnly()) {
    return;
  }
  const auto& widgets = m_layout.widgets();
  const auto it = std::ranges::find(widgets, id, &GridWidgetState::id);
  if (it == widgets.end()) {
    return;
  }
  auto settings = it->settings;
  settings.insert_or_assign(key, std::move(value));
  if (m_layout.update(id, it->type, it->enabled, std::move(settings))) {
    saveLayout(true, m_requested.grid);
    if (m_host != nullptr) {
      m_host->rebuild(m_layout.shown());
    }
    if (isEditing()) {
      m_overlay->requestLayout();
    }
  }
}

bool DesktopWidgetsController::dropFilesAt(
    wl_output* output, float x, float y, const std::vector<std::filesystem::path>& paths
) {
  if (isEditing() || m_host == nullptr) {
    return false;
  }
  return m_host->dropFilesAt(output, x, y, paths);
}

void DesktopWidgetsController::layoutEdited() {
  if (!saveLayout(true, m_requested.grid)) {
    notify::error(
        kShellNotificationAppName, i18n::tr("desktop-widgets.edit.save-failed-title"),
        i18n::tr("desktop-widgets.edit.save-failed-body"), NoticeTarget::Nothing{}
    );
  }
  m_host->rebuild(m_layout.shown());
}

void DesktopWidgetsController::moveWidget(const std::string& id, const std::string& screen, float x, float y) {
  if (m_layout.move(id, screen, x, y)) {
    layoutEdited();
  }
}

void DesktopWidgetsController::resizeWidget(const std::string& id, desktop_widgets::WidgetSize size) {
  const auto shown = m_layout.shown();
  const auto placed = std::ranges::find(shown, id, [](const auto& each) { return each.widget.id; });
  const desktop_widgets::LayoutScreen* screen =
      placed != shown.end() ? m_layout.screenFor(placed->widget.outputName) : nullptr;
  if (screen == nullptr) {
    return;
  }
  const desktop_widgets::WidgetExtent extent = desktop_widgets::extentOf(size);
  const float width = extent.width * screen->grid.scale;
  const float height = extent.height * screen->grid.scale;
  const auto& box = placed->box;
  if (m_layout.resize(
          id, {box.x + (box.width - width) * 0.5F, box.y + (box.height - height) * 0.5F, width, height}
      )) {
    layoutEdited();
  }
}

void DesktopWidgetsController::removeWidget(const std::string& id) {
  const auto before = m_layout.widgets();
  const auto it = std::ranges::find(before, id, &GridWidgetState::id);
  if (it == before.end() || !m_layout.remove(id)) {
    return;
  }
  layoutEdited();
  if (!m_notice) {
    return;
  }
  m_notice(
      i18n::tr("desktop-widgets.edit.removed", "name", desktop_edit::widgetName(it->type)),
      [this, alive = std::weak_ptr<int>(m_alive), before, after = m_layout.widgets()] {
        // A layout that changed since is not put back over.
        if (!alive.expired() && !isEditing() && m_layout.widgets() == after) {
          m_layout.load(before, kDesktopWidgetsSchemaVersion);
          layoutEdited();
        }
      }
  );
}

void DesktopWidgetsController::openWidgetMenu(const DesktopWidgetMenuRequest& request) {
  if (m_renderContext == nullptr || m_config == nullptr) {
    return;
  }
  const auto& widgets = m_layout.widgets();
  const auto it = std::ranges::find(widgets, request.id, &GridWidgetState::id);
  if (it == widgets.end()) {
    return;
  }
  const bool hasSettings = !desktop_edit::styleSpecs(it->type, it->settings, m_config->config()).empty();
  std::vector<ContextMenuControlEntry> entries =
      desktop_edit::widgetMenu(m_layout, request.id, request.own, hasSettings);
  if (entries.empty()) {
    return;
  }
  if (m_menu == nullptr) {
    m_menu = std::make_unique<ContextMenuPopup>(*m_wayland, *m_renderContext);
  }
  m_menu->setShadowConfig(shadowSettings(m_config->config()));
  m_menu->setOnActivate([this, id = request.id](const ContextMenuControlEntry& entry) {
    const auto command = static_cast<desktop_edit::MenuCommand>(entry.id);
    if (const auto size = desktop_edit::sizeOf(command)) {
      resizeWidget(id, *size);
      return;
    }
    switch (command) {
    case desktop_edit::MenuCommand::Own:
      m_host->runMenuAction(id);
      break;
    case desktop_edit::MenuCommand::Settings:
      enterEdit();
      m_overlay->showSettings(id);
      break;
    case desktop_edit::MenuCommand::Remove:
      removeWidget(id);
      break;
    case desktop_edit::MenuCommand::EditWidgets:
      enterEdit();
      break;
    default:
      break;
    }
  });
  m_menuSurface = &request.surface;
  m_menu->open(ContextMenuPopupRequest{
      .entries = std::move(entries),
      .minMenuWidth = Tokens::componentMenuFixedWidth * m_uiScale,
      .contentScale = m_uiScale,
      .maxVisible = 16,
      .anchor = ContextMenuPopup::pointerAnchor(
          static_cast<std::int32_t>(request.x), static_cast<std::int32_t>(request.y)
      ),
      .parent = PopupParent{.surface = &request.surface, .output = m_wayland->outputId(request.output)},
      .pointerParentSurface = &request.surface,
      .inputSerial = request.serial,
      .placement = ContextMenuPopup::pointerPlacement(),
  });
}

bool DesktopWidgetsController::onPointerEvent(const PointerEvent& event) {
  if (m_menu != nullptr && m_menu->isOpen()) {
    if (m_menu->onPointerEvent(event)) {
      return true;
    }
    if (event.type == PointerEvent::Type::Button && event.pressed) {
      m_menu->close();
    }
  }
  if (isEditing() && m_overlay->onPointerEvent(event)) {
    return true;
  }
  if (m_host != nullptr) {
    return m_host->onPointerEvent(event);
  }
  return false;
}

void DesktopWidgetsController::onKeyboardEvent(const KeyboardEvent& event) {
  if (isEditing()) {
    m_overlay->onKeyboardEvent(event);
  }
}

void DesktopWidgetsController::loadFromConfig() {
  if (m_config == nullptr) {
    return;
  }
  const DesktopWidgetsConfig& config = m_config->config().features.get<DesktopWidgetsConfig>();
  const DesktopWidgetsConfig seen = std::exchange(m_configSeen, config);
  // The layout may hold a conversion or an edit that is not on disk: it is replaced only when the widgets
  // themselves changed, not for our own save coming back, nor for the grid or the enabled toggle.
  if (m_loaded && (sameWidgets(config, seen) || sameWidgets(config, m_requested))) {
    m_requested.enabled = config.enabled;
    m_requested.grid = config.grid;
    return;
  }
  m_requested = config;
  m_unsaved = false;
  std::vector<GridWidgetState> widgets = config.widgets;
  for (auto& widget : widgets) {
    normalizeDesktopWidgetSettings(widget);
  }
  if (isEditing()) {
    m_overlay->configReloaded(std::move(widgets), config.schemaVersion);
  } else {
    m_layout.load(std::move(widgets), config.schemaVersion);
  }
  m_loaded = true;
  scheduleRelayout();
}

bool DesktopWidgetsController::saveLayout(bool userEdit, const DesktopWidgetsGridState& grid) {
  if (m_config == nullptr || m_layout.readOnly()) {
    return false;
  }
  // What the layout derives (a conversion, a smaller screen) is written only over a layout the shell itself wrote: a
  // save copies config.toml's widgets into the overrides, which then hide the user's later config.toml edits.
  if (!userEdit && !widgets::desktopWidgetsInOverrides(*m_config)) {
    return true;
  }
  DesktopWidgetsConfig next = m_requested;
  next.schemaVersion = kDesktopWidgetsSchemaVersion;
  next.grid = grid;
  next.widgets = m_layout.widgets();
  if (next == m_requested && !m_unsaved) {
    return true;
  }
  // Before the save: its reload comes back inside the call and must be known as our own.
  m_requested = next;
  // A refused save keeps the layout in memory, for the next one to write.
  m_unsaved = !widgets::setDesktopWidgetsState(*m_config, next);
  return !m_unsaved;
}

void DesktopWidgetsController::onSaveFailed() {
  // Another file's failure says nothing about the layout.
  if (!m_config->overridesUnwritten()) {
    return;
  }
  m_unsaved = true;
  if (isEditing()) {
    m_overlay->saveFailed();
  }
}

std::vector<std::string> DesktopWidgetsController::depthWallpapers() const {
  return m_host != nullptr ? m_host->depthWallpapers() : std::vector<std::string>{};
}

void DesktopWidgetsController::setDepthWallpapersChanged(std::function<void()> callback) {
  if (m_host != nullptr) {
    m_host->setDepthWallpapersChanged(std::move(callback));
  }
}

void DesktopWidgetsController::setDepthStatus(
    std::function<std::optional<WallpaperDepth::Status>(const std::string& picture)> status
) {
  if (m_host != nullptr) {
    m_host->setDepthStatus(std::move(status));
  }
}

void DesktopWidgetsController::onDepthMasksChanged() {
  if (m_host != nullptr) {
    m_host->onDepthMasksChanged();
  }
}

void DesktopWidgetsController::fitClock(
    GridWidgetState& widget, const desktop_widgets::LayoutScreen& screen, const desktop_widgets::WidgetBox& box
) const {
  const bool words = widget.type == desktop_clock::kWordsType;
  const float least = words ? Tokens::componentDesktopClockWordsMin : Tokens::componentDesktopClockSizeMin;
  // The date and the margin do not grow with the digits: the second step makes up for them.
  for (int step = 0; step < 3; ++step) {
    const auto now = clockSize(widget, screen, box);
    if (!now || !(now->width > 0.0F) || !(now->height > 0.0F)) {
      return;
    }
    const float size = desktop_clock::settingsFrom(widget.type, widget.settings).size;
    const float grown =
        size * std::min(box.width / screen.grid.scale / now->width, box.height / screen.grid.scale / now->height);
    const float next = std::clamp(std::round(grown), least, static_cast<float>(Tokens::componentDesktopClockSizeMax));
    if (next == size) {
      return;
    }
    widget.settings.insert_or_assign("size", static_cast<double>(next));
  }
}

std::optional<desktop_widgets::WidgetExtent> DesktopWidgetsController::clockSize(
    GridWidgetState& widget, const desktop_widgets::LayoutScreen& screen, const desktop_widgets::WidgetBox& box
) const {
  if (!desktop_clock::drawn(widget.type, widget.settings) || m_renderContext == nullptr) {
    return std::nullopt;
  }
  if (widget.type == desktop_clock::kClockType && !widget.settings.contains("size")) {
    widget.settings.insert_or_assign(
        "size", static_cast<double>(std::round(desktop_clock::sizeFromBox(box.width, box.height, screen.grid.scale)))
    );
  }
  const WaylandOutput* output =
      m_wayland != nullptr ? desktop_widgets::findOutputByKey(*m_wayland, screen.key) : nullptr;
  const ClockMeasured wanted{
      .settings = desktop_clock::settingsFrom(widget.type, widget.settings),
      .hour24 = m_config == nullptr || formatIs24Hour(localeSettings(m_config->config()).timeFormat),
      .outputScale = output != nullptr ? output->configuredScale() : 1.0F,
      .scale = screen.grid.scale,
  };
  const auto known = std::ranges::find(m_clockSizes, wanted, &std::pair<ClockMeasured, desktop_widgets::WidgetExtent>::first);
  if (known != m_clockSizes.end()) {
    return known->second;
  }
  ScaledRenderer renderer(*m_renderContext, wanted.outputScale);
  const auto [width, height] = clockBox(renderer, wanted.settings, wanted.hour24, wanted.scale);
  const desktop_widgets::WidgetExtent size{width / wanted.scale, height / wanted.scale};
  constexpr std::size_t kKept = 16;
  if (m_clockSizes.size() >= kKept) {
    m_clockSizes.erase(m_clockSizes.begin());
  }
  m_clockSizes.emplace_back(wanted, size);
  return size;
}

float DesktopWidgetsController::uiScale() const {
  return desktop_widgets::widgetContentScale(m_config != nullptr ? accessibilitySettings(m_config->config()).uiScale : 1.0F);
}

void DesktopWidgetsController::scheduleRelayout() {
  if (m_relayoutPending) {
    return;
  }
  m_relayoutPending = true;
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_relayoutPending = false;
    relayout();
  });
}

void DesktopWidgetsController::requestWorkAreas() {
  if (m_platform == nullptr || !m_platform->tracksOutputWorkAreas()) {
    return;
  }
  std::unordered_map<std::uint32_t, wl_output*> present;
  for (const auto& output : m_wayland->outputs()) {
    if (output.done && output.output != nullptr && output.hasUsableGeometry()) {
      present.emplace(output.name, output.output);
    }
  }
  const auto gone = [&present](std::uint32_t name) { return !present.contains(name); };
  std::erase_if(m_askedOutputs, gone);
  std::erase_if(m_answeredOutputs, gone);
  for (const auto& [name, output] : present) {
    if (!m_askedOutputs.insert(name).second) {
      continue;
    }
    m_wayland->whenReservationsShown(output, [this, alive = std::weak_ptr<int>(m_alive), name] {
      if (!alive.expired()) {
        askWorkAreas(name);
      }
    });
  }
}

void DesktopWidgetsController::askWorkAreas(std::uint32_t outputName) {
  if (!m_askedOutputs.contains(outputName)) {
    return;
  }
  m_platform->requestOutputWorkAreas([this, alive = std::weak_ptr<int>(m_alive), outputName] {
    if (alive.expired() || !m_askedOutputs.contains(outputName)) {
      return;
    }
    m_answeredOutputs.insert(outputName);
    scheduleRelayout();
  });
}

std::optional<desktop_widgets::WidgetBox> DesktopWidgetsController::workAreaOf(const WaylandOutput& output) const {
  if (m_platform == nullptr || !m_platform->tracksOutputWorkAreas()) {
    return desktop_widgets::WidgetBox{
        0.0F, 0.0F, desktop_widgets::outputLogicalWidth(output), desktop_widgets::outputLogicalHeight(output)
    };
  }
  // Not known yet: nothing converts or shows here until the compositor has answered for this output.
  const auto workAreas = m_platform->outputWorkAreas();
  if (!workAreas || !m_answeredOutputs.contains(output.name)) {
    return std::nullopt;
  }
  const auto found = workAreas->find(desktop_widgets::outputKey(output));
  if (found == workAreas->end()) {
    return std::nullopt;
  }
  return desktop_widgets::WidgetBox{
      static_cast<float>(found->second.x), static_cast<float>(found->second.y),
      static_cast<float>(found->second.width), static_cast<float>(found->second.height)
  };
}

std::vector<WidgetEditOverlay::Screen> DesktopWidgetsController::editScreens() const {
  std::vector<WidgetEditOverlay::Screen> screens;
  for (const auto& screen : m_layout.screens()) {
    const WaylandOutput* output = desktop_widgets::findOutputByKey(*m_wayland, screen.key);
    if (output == nullptr) {
      continue;
    }
    if (const auto area = workAreaOf(*output)) {
      screens.push_back({
          .key = screen.key,
          .originX = static_cast<float>(output->logicalX),
          .originY = static_cast<float>(output->logicalY),
          .width = screen.width,
          .height = screen.height,
          .usable = *area,
          // Andromeda takes the bar, the dock and the windows away while the desktop is arranged.
          .controls = compositors::isAndromeda()
              ? desktop_widgets::WidgetBox{0.0F, 0.0F, screen.width, screen.height}
              : *area,
      });
    }
  }
  return screens;
}

std::vector<desktop_widgets::LayoutScreen> DesktopWidgetsController::layoutScreens() const {
  std::vector<desktop_widgets::LayoutScreen> screens;
  for (const auto& output : m_wayland->outputs()) {
    if (!output.done || output.output == nullptr || !output.hasUsableGeometry()) {
      continue;
    }
    const std::string key = desktop_widgets::outputKey(output);
    const float width = desktop_widgets::outputLogicalWidth(output);
    const float height = desktop_widgets::outputLogicalHeight(output);
    const auto area = workAreaOf(output);
    if (!area) {
      continue;
    }
    screens.push_back({
        .key = key,
        .width = width,
        .height = height,
        .usableX = area->x,
        .usableY = area->y,
        .grid = desktop_widgets::gridFor(area->width, area->height, Tokens::spaceP24 * m_uiScale, m_uiScale),
    });
  }
  return screens;
}

void DesktopWidgetsController::relayout() {
  if (!m_initialized || m_wayland == nullptr) {
    return;
  }
  std::vector<desktop_widgets::LayoutScreen> screens = layoutScreens();
  const bool anyScreen = !screens.empty();
  m_layout.setScreens(std::move(screens), [this](std::string_view name) -> std::optional<std::string> {
    const WaylandOutput* output = desktop_widgets::selectOutput(m_wayland->outputs(), std::string(name)).output;
    return output != nullptr ? std::optional{desktop_widgets::outputKey(*output)} : std::nullopt;
  });
  for (const auto& widget : m_layout.widgets()) {
    if (!widget.outputName.empty()
        && desktop_widgets::selectOutput(m_wayland->outputs(), widget.outputName).ambiguous) {
      kLayoutLog.warn(
          "widget {} output selector '{}' matches multiple monitors; use a unique description or serial", widget.id,
          widget.outputName
      );
    }
  }
  if (anyScreen) {
    saveLayout(false, m_requested.grid);
  }
  if (m_host != nullptr) {
    m_host->rebuild(m_layout.shown());
  }
  if (isEditing()) {
    m_overlay->setScreens(editScreens());
  }
}

void DesktopWidgetsController::applyVisibility() {
  if (!m_initialized || m_host == nullptr || m_config == nullptr) {
    return;
  }

  // The runtime override resolves against the saved setting: ForceShown reveals widgets even when the
  // setting is disabled, ForceHidden suppresses them even when enabled, FollowConfig honors it.
  if (!runtimeWantsVisible()) {
    exitEdit();
    m_host->hide();
    return;
  }

  m_host->show(m_layout.shown());
}

void DesktopWidgetsController::handleConfigReload() {
  if (!m_initialized) {
    return;
  }

  // An explicit change to the saved enable toggle cancels any IPC runtime override, so the settings
  // UI takes back control. Gated on an actual transition: unrelated reloads leave the override intact.
  if (m_config != nullptr) {
    const bool enabled = m_config->config().features.get<DesktopWidgetsConfig>().enabled;
    if (enabled != m_lastEnabled) {
      m_lastEnabled = enabled;
      m_runtimeVisibility = RuntimeVisibility::FollowConfig;
    }
  }
  pruneWallpaperMasks();
  m_clockSizes.clear();

  const bool calendarChanged = m_config != nullptr && m_config->lastChange().changed<CalendarConfig>();
  loadFromConfig();
  if (const float scale = uiScale(); scale != m_uiScale) {
    m_uiScale = scale;
    scheduleRelayout();
  }
  if (m_host != nullptr) {
    m_host->rebuild(m_layout.shown());
    if (calendarChanged) {
      m_host->requestLayout();
    }
    // Plugin-level settings live in [plugin_settings], outside the widget snapshot, so
    // the host's instance diff cannot see them change.
    if (m_config != nullptr && (m_config->lastChange().features.changed<PluginsConfig>()
            || m_config->lastChange().features.changed<settings::PluginSettings>())) {
      m_host->reloadPluginWidgets();
    }
  }
  applyVisibility();
}
