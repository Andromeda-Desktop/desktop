#include "shell/desktop/desktop_widgets_controller.h"

#include "compositors/compositor_detect.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "design_tokens.h"
#include "ipc/ipc_service.h"
#include "render/render_target.h"
#include "shell/desktop/clock_model.h"
#include "shell/desktop/desktop_widget_layout.h"
#include "shell/desktop/desktop_widgets_host.h"
#include "shell/desktop/editor/desktop_widgets_editor.h"
#include "shell/desktop/glass_clock_widget.h"
#include "shell/desktop/widget_editor_adapter.h"
#include "shell/lockscreen/lockscreen_widgets_controller.h"
#include "time/time_format.h"
#include "wayland/wayland_connection.h"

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

DesktopWidgetsController::~DesktopWidgetsController() = default;

void DesktopWidgetsController::initialize(const DesktopWidgetsControllerServices& services) {
  m_wayland = &services.widgets.wayland;
  m_config = services.widgets.config;
  m_lockscreenWidgets = services.lockscreenWidgets;
  m_renderContext = services.widgets.renderContext;
  m_platform = services.widgets.runtime.platform;
  m_host = std::make_unique<DesktopWidgetsHost>();
  m_host->initialize(services.widgets);
  m_host->setWidgetSettingWriter([this](const std::string& id, const std::string& key, WidgetSettingValue value) {
    writeWidgetSetting(id, key, std::move(value));
  });
  m_editor = std::make_unique<DesktopWidgetsEditor>(DesktopWidgetsEditorProfile::desktop());
  m_editor->initialize(services.widgets);
  m_editor->setExitRequestedCallback([this] { exitEdit(); });
  m_editor->setSettleCallback([this](std::vector<DesktopWidgetState>& widgets) { applyEdits(widgets); });
  m_uiScale = uiScale();
  m_layout.setFootprint([this](
                            GridWidgetState& widget, const desktop_widgets::LayoutScreen& screen,
                            const desktop_widgets::WidgetBox& box
                        ) { return clockSpan(widget, screen, box); });
  loadFromConfig();
  m_initialized = true;
  if (m_config != nullptr) {
    m_lastEnabled = m_config->config().desktopWidgets.enabled;
  }
  applyVisibility();

  if (m_config != nullptr) {
    m_config->addReloadCallback([this] { handleConfigReload(); }, "desktop-widgets");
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
    return m_config != nullptr && m_config->config().desktopWidgets.enabled;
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
  if (!m_initialized) {
    return false;
  }
  return runtimeWantsVisible() && !m_displaySuppressed && !isEditing();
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
  if (m_config == nullptr || m_config->getWallpaperPath(outputName) != mask->wallpaperPath) {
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
    return m_config->getWallpaperPath(item.first) != item.second.wallpaperPath;
  });
  if (removed != 0) {
    syncWallpaperMasks();
  }
}

void DesktopWidgetsController::onOutputChange() {
  if (!m_initialized) {
    return;
  }
  pruneWallpaperMasks();
  if (isEditing()) {
    m_editor->onOutputChange();
  } else if (m_host != nullptr) {
    m_host->onOutputChange();
  }
  requestWorkAreas();
  scheduleRelayout();
}

void DesktopWidgetsController::onSecondTick() {
  if (!m_initialized) {
    return;
  }
  if (isEditing()) {
    m_editor->onSecondTick();
  } else if (m_host != nullptr) {
    m_host->onSecondTick();
  }
}

bool DesktopWidgetsController::wantsSecondTicks() const {
  if (!m_initialized) {
    return false;
  }
  // The editor owns the surfaces while it is open, and it mirrors the live
  // widget values, so keep second precision for its duration.
  if (isEditing()) {
    return true;
  }
  return m_host != nullptr && m_host->wantsSecondTicks();
}

void DesktopWidgetsController::requestUpdate() {
  if (!m_initialized) {
    return;
  }
  if (isEditing()) {
    m_editor->requestUpdate();
  } else if (m_host != nullptr) {
    m_host->requestUpdate();
  }
}

void DesktopWidgetsController::requestLayout() {
  if (!m_initialized) {
    return;
  }
  if (isEditing()) {
    m_editor->requestLayout();
  } else if (m_host != nullptr) {
    m_host->requestLayout();
  }
}

void DesktopWidgetsController::requestRedraw() {
  if (!m_initialized) {
    return;
  }
  if (isEditing()) {
    m_editor->requestRedraw();
  } else if (m_host != nullptr) {
    m_host->requestRedraw();
  }
}

void DesktopWidgetsController::enterEdit() {
  if (!m_initialized || m_editor == nullptr || m_host == nullptr || isEditing()) {
    return;
  }
  if (m_lockscreenWidgets != nullptr && m_lockscreenWidgets->isEditing()) {
    m_lockscreenWidgets->exitEdit();
  }
  if (m_config != nullptr && !m_config->config().desktopWidgets.enabled) {
    return;
  }
  if (m_layout.readOnly()) {
    kLayoutLog.warn("the widget layout was made by a newer version and cannot be edited");
    return;
  }
  if (m_onEnterEdit) {
    m_onEnterEdit();
  }
  m_editorBase = desktop_widgets::editorWidgets(m_layout);
  m_userEdited = false;
  // Open the editor before tearing down host widgets so the PipeWire spectrum
  // listener hand-off does not briefly drop to zero listeners (which resets the
  // stream and leaves a new editor instance with empty spectrum values).
  m_editor->open(
      DesktopWidgetsEditorSnapshot{
          .enabled = m_requested.enabled,
          .schemaVersion = kDesktopWidgetsSchemaVersion,
          .grid = m_requested.grid,
          .widgets = m_editorBase,
      }
  );
  m_host->hide();
}

void DesktopWidgetsController::exitEdit() {
  if (!isEditing() || m_editor == nullptr) {
    return;
  }

  // Shown before the editor goes, for the same spectrum listener hand-off.
  m_host->show(m_layout.shown());
  finishEdit(m_editor->close());
  applyVisibility();
  if (m_onExitEdit) {
    m_onExitEdit();
  }
}

void DesktopWidgetsController::applyEdits(std::vector<DesktopWidgetState>& widgets) {
  for (auto& widget : widgets) {
    normalizeDesktopWidgetSettings(widget);
  }
  if (desktop_widgets::applyEditorWidgets(m_layout, m_editorBase, widgets)) {
    m_userEdited = true;
  }
}

void DesktopWidgetsController::finishEdit(DesktopWidgetsEditorSnapshot result) {
  applyEdits(result.widgets);
  saveLayout(m_userEdited || !(result.grid == m_requested.grid), result.grid);
  m_userEdited = false;
  m_editorBase.clear();
  if (m_host != nullptr) {
    m_host->rebuild(m_layout.shown());
  }
  // Screens may have changed while the editor held the layout.
  scheduleRelayout();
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

void DesktopWidgetsController::suppressDisplay() {
  m_displaySuppressed = true;
  if (isEditing()) {
    exitEdit();
  } else if (m_host != nullptr) {
    m_host->hide();
  }
}

void DesktopWidgetsController::unsuppressDisplay() {
  m_displaySuppressed = false;
  applyVisibility();
}

bool DesktopWidgetsController::isEditing() const noexcept { return m_editor != nullptr && m_editor->isOpen(); }

std::optional<LayerPopupParentContext>
DesktopWidgetsController::popupParentContextForSurface(Surface* surface) const {
  if (!isEditing() || m_editor == nullptr) {
    return std::nullopt;
  }
  return m_editor->popupParentContextForSurface(surface);
}

std::optional<LayerPopupParentContext> DesktopWidgetsController::fallbackPopupParentContext() const {
  if (!isEditing() || m_editor == nullptr) {
    return std::nullopt;
  }
  return m_editor->fallbackPopupParentContext();
}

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
    if (m_host != nullptr && !isEditing()) {
      m_host->rebuild(m_layout.shown());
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

bool DesktopWidgetsController::onPointerEvent(const PointerEvent& event) {
  if (isEditing() && m_editor != nullptr) {
    return m_editor->onPointerEvent(event);
  }
  if (m_host != nullptr) {
    return m_host->onPointerEvent(event);
  }
  return false;
}

void DesktopWidgetsController::onKeyboardEvent(const KeyboardEvent& event) {
  if (!isEditing() || m_editor == nullptr) {
    return;
  }
  m_editor->onKeyboardEvent(event);
}

void DesktopWidgetsController::loadFromConfig() {
  if (m_config == nullptr) {
    return;
  }
  const DesktopWidgetsConfig& config = m_config->config().desktopWidgets;
  const DesktopWidgetsConfig seen = std::exchange(m_configSeen, config);
  // The layout may hold a conversion or an edit that is not on disk: it is replaced only when the widgets
  // themselves changed, not for our own save coming back, nor for the grid or the enabled toggle.
  if (m_loaded && (sameWidgets(config, seen) || sameWidgets(config, m_requested))) {
    m_requested.enabled = config.enabled;
    m_requested.grid = config.grid;
    return;
  }
  m_requested = config;
  std::vector<GridWidgetState> widgets = config.widgets;
  for (auto& widget : widgets) {
    normalizeDesktopWidgetSettings(widget);
  }
  m_layout.load(std::move(widgets), config.schemaVersion);
  m_loaded = true;
  scheduleRelayout();
}

void DesktopWidgetsController::saveLayout(bool userEdit, const DesktopWidgetsGridState& grid) {
  if (m_config == nullptr || m_layout.readOnly()) {
    return;
  }
  // What the layout derives (a conversion, a smaller screen) is written only over a layout the shell itself wrote: a
  // save copies config.toml's widgets into the overrides, which then hide the user's later config.toml edits.
  if (!userEdit && !m_config->desktopWidgetsInOverrides()) {
    return;
  }
  DesktopWidgetsConfig next = m_requested;
  next.schemaVersion = kDesktopWidgetsSchemaVersion;
  next.grid = grid;
  next.widgets = m_layout.widgets();
  if (next == m_requested) {
    return;
  }
  m_requested = next;
  // A refused save is reported by the config service; the layout stays in memory.
  (void)m_config->setDesktopWidgetsState(next);
}

std::vector<std::string> DesktopWidgetsController::depthWallpapers() const {
  return m_host != nullptr ? m_host->depthWallpapers() : std::vector<std::string>{};
}

void DesktopWidgetsController::setDepthWallpapersChanged(std::function<void()> callback) {
  if (m_host != nullptr) {
    m_host->setDepthWallpapersChanged(std::move(callback));
  }
}

void DesktopWidgetsController::onDepthMasksChanged() {
  if (m_host != nullptr) {
    m_host->onDepthMasksChanged();
  }
}

std::optional<desktop_widgets::GridSpan> DesktopWidgetsController::clockSpan(
    GridWidgetState& widget, const desktop_widgets::LayoutScreen& screen, const desktop_widgets::WidgetBox& box
) const {
  if (widget.type != "clock" || !desktop_clock::drawsClock(widget.settings) || m_renderContext == nullptr) {
    return std::nullopt;
  }
  if (!widget.settings.contains("size")) {
    widget.settings.insert_or_assign(
        "size", static_cast<double>(std::round(desktop_clock::sizeFromBox(box.width, box.height, screen.grid.scale)))
    );
  }
  const WaylandOutput* output =
      m_wayland != nullptr ? desktop_widgets::findOutputByKey(*m_wayland, screen.key) : nullptr;
  ScaledRenderer renderer(*m_renderContext, output != nullptr ? output->configuredScale() : 1.0F);
  return clockFootprint(
      renderer, desktop_clock::settingsFrom(widget.settings),
      m_config == nullptr || formatIs24Hour(m_config->config().shell.timeFormat), screen.grid
  );
}

float DesktopWidgetsController::uiScale() const {
  return desktop_widgets::widgetContentScale(m_config != nullptr ? m_config->config().accessibility.uiScale : 1.0F);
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

std::vector<desktop_widgets::LayoutScreen> DesktopWidgetsController::layoutScreens() const {
  const bool tracked = m_platform != nullptr && m_platform->tracksOutputWorkAreas();
  const auto workAreas = tracked ? m_platform->outputWorkAreas() : std::nullopt;

  std::vector<desktop_widgets::LayoutScreen> screens;
  for (const auto& output : m_wayland->outputs()) {
    if (!output.done || output.output == nullptr || !output.hasUsableGeometry()) {
      continue;
    }
    const std::string key = desktop_widgets::outputKey(output);
    const float width = desktop_widgets::outputLogicalWidth(output);
    const float height = desktop_widgets::outputLogicalHeight(output);
    OutputWorkArea area{0, 0, static_cast<int>(width), static_cast<int>(height)};
    if (tracked) {
      // Not known yet: nothing converts or shows here until the compositor has answered for this output.
      if (!workAreas || !m_answeredOutputs.contains(output.name)) {
        continue;
      }
      const auto found = workAreas->find(key);
      if (found == workAreas->end()) {
        continue;
      }
      area = found->second;
    }
    screens.push_back({
        .key = key,
        .width = width,
        .height = height,
        .usableX = static_cast<float>(area.x),
        .usableY = static_cast<float>(area.y),
        .grid = desktop_widgets::gridFor(
            static_cast<float>(area.width), static_cast<float>(area.height), Tokens::spaceP24 * m_uiScale, m_uiScale
        ),
    });
  }
  return screens;
}

void DesktopWidgetsController::relayout() {
  // The editor's changes belong to the screens it opened on; finishEdit schedules the next layout.
  if (!m_initialized || m_wayland == nullptr || isEditing()) {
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
}

void DesktopWidgetsController::applyVisibility() {
  if (!m_initialized || m_host == nullptr || m_config == nullptr) {
    return;
  }

  // The runtime override resolves against the saved setting: ForceShown reveals widgets even when the
  // setting is disabled, ForceHidden suppresses them even when enabled, FollowConfig honors it.
  if (!runtimeWantsVisible()) {
    if (isEditing() && m_editor != nullptr) {
      finishEdit(m_editor->close());
    }
    m_host->hide();
    return;
  }

  if (m_displaySuppressed || isEditing()) {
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
    const bool enabled = m_config->config().desktopWidgets.enabled;
    if (enabled != m_lastEnabled) {
      m_lastEnabled = enabled;
      m_runtimeVisibility = RuntimeVisibility::FollowConfig;
    }
  }
  pruneWallpaperMasks();

  const bool calendarChanged = m_config != nullptr && m_config->lastChange().calendar;
  loadFromConfig();
  if (const float scale = uiScale(); scale != m_uiScale) {
    m_uiScale = scale;
    scheduleRelayout();
  }
  if (!isEditing()) {
    if (m_host != nullptr) {
      m_host->rebuild(m_layout.shown());
      if (calendarChanged) {
        m_host->requestLayout();
      }
      // Plugin-level settings live in [plugin_settings], outside the widget snapshot, so
      // the host's instance diff cannot see them change.
      if (m_config != nullptr && m_config->lastChange().plugins) {
        m_host->reloadPluginWidgets();
      }
    }
  } else if (calendarChanged && m_editor != nullptr) {
    m_editor->requestLayout();
  }
  applyVisibility();
}
