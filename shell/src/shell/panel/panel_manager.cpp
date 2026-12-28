#include "shell/panel/panel_manager.h"

#include "shell/panel/panel_edge_placement.h"
#include "core/input/cursor_shape.h"

#include "compositors/compositor_platform.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/input/key_chord.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/scoped_timer.h"
#include "core/ui_phase.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "render/animation/motion_service.h"
#include "render/render_context.h"
#include "render/scene/input_area.h"
#include "bar/bar_corner_shape.h"
#include "bar/bar_reserved_zone.h"
#include "shell/chrome_edges.h"
#include "shell/panel/panel.h"
#include "shell/panel/panel_surface_style.h"
#include "shell/screen_position.h"
#include "ui/surface_shadow.h"
#include "shell/tooltip/tooltip_manager.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/controls/select_dropdown_popup.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/plugin_id.h"
#include "util/string_utils.h"
#include "util/sys_utils.h"
#include "wayland/glass_surface.h"
#include "wayland/hyprland/focus_grab_service.h"
#include "wayland/layer_surface.h"
#include "wayland/wayland_connection.h"
#include "wayland/wayland_seat.h"

#include <algorithm>
#include <limits>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <wayland-client-protocol.h>

PanelManager* PanelManager::s_instance = nullptr;

namespace {
  // An attached panel shares its bar's layer; an `auto` bar is on Overlay for as long as the panel is open.
  LayerShellLayer attachedPanelLayerFromBarSetting(std::string_view layer) {
    return layer == "auto" ? LayerShellLayer::Overlay : layerShellLayerFromConfig(layer);
  }

  constexpr double kScaleOpenFrom = 0.92;
  constexpr double kSheetShadowLevel = 2.0; // elevation.e3: sheets are on the over plane
  constexpr float kMorphMarginRatio = 0.08F;

  constexpr Logger kLog("panel");
  constexpr auto kKeyboardRelaxDelay = std::chrono::milliseconds(100);

  // Layer-shell keyboard interactivity for a panel surface: `initial` is applied at
  // map time, `relaxed` (when set) shortly after by m_keyboardRelaxTimer.
  struct PanelKeyboardPlan {
    LayerShellKeyboard initial = LayerShellKeyboard::None;
    std::optional<LayerShellKeyboard> relaxed;
  };

  // A panel asking for None never takes keyboard focus, so the app the user is
  // typing into keeps it. Everything else reproduces the per-path behavior the
  // compositor workarounds need: a focus grab maps Exclusive so the panel wins the
  // keyboard from the grab and hands it back once settled, and an attached panel
  // takes focus only after the bar-anchored map, which the reveal would otherwise
  // race. `mode` therefore only selects between OnDemand and Exclusive on the
  // detached path of a compositor without focus-grab support.
  PanelKeyboardPlan
  resolvePanelKeyboardPlan(LayerShellKeyboard mode, bool hasFocusGrab, bool grabWillActivate, bool attached) {
    if (mode == LayerShellKeyboard::None) {
      return {.initial = LayerShellKeyboard::None, .relaxed = std::nullopt};
    }
    if (hasFocusGrab) {
      return {
          .initial = LayerShellKeyboard::Exclusive,
          .relaxed = grabWillActivate ? std::optional{LayerShellKeyboard::OnDemand} : std::nullopt
      };
    }
    if (attached) {
      return {.initial = LayerShellKeyboard::None, .relaxed = LayerShellKeyboard::Exclusive};
    }
    return {.initial = mode, .relaxed = std::nullopt};
  }

  bool blurTraceEnabled() {
    static const bool enabled = SysUtils::isEnvFlagOn("ANDROMEDA_BLUR_TRACE") || SysUtils::isEnvFlagOn("NOCTALIA_BLUR_TRACE");
    return enabled;
  }

  struct BarVisibleRect {
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::int32_t right = 0;
    std::int32_t bottom = 0;
  };

  BarVisibleRect
  resolveBarVisibleRect(const BarConfig& barConfig, std::int32_t outputWidth, std::int32_t outputHeight) {
    const bool barIsBottom = barConfig.position == "bottom";
    const bool barIsLeft = barConfig.position == "left";
    const bool barIsRight = barConfig.position == "right";
    const bool barIsVertical = barIsLeft || barIsRight;
    const std::int32_t mEdge = std::max(0, barConfig.marginEdge);
    const std::int32_t mEnds = std::max(0, barConfig.marginEnds);
    const std::int32_t thickness = std::max(0, barConfig.thickness);

    const std::int32_t left =
        barIsRight ? std::max(0, outputWidth - mEdge - thickness) : (barIsVertical ? mEdge : mEnds);
    const std::int32_t top =
        barIsBottom ? std::max(0, outputHeight - mEdge - thickness) : (barIsVertical ? mEnds : mEdge);
    const std::int32_t right = barIsVertical ? left + thickness : std::max(left, outputWidth - mEnds);
    const std::int32_t bottom = barIsVertical ? std::max(top, outputHeight - mEnds) : top + thickness;

    return BarVisibleRect{
        .left = left,
        .top = top,
        .right = right,
        .bottom = bottom,
    };
  }

  std::int32_t anchoredSurfaceOrigin(
      std::uint32_t anchor, std::uint32_t startAnchor, std::uint32_t endAnchor, std::int32_t startMargin,
      std::int32_t endMargin, std::int32_t outputExtent, std::int32_t surfaceExtent
  ) {
    const bool anchoredStart = (anchor & startAnchor) != 0;
    const bool anchoredEnd = (anchor & endAnchor) != 0;
    if (anchoredStart != anchoredEnd) {
      return anchoredStart ? startMargin : outputExtent - surfaceExtent - endMargin;
    }
    return (outputExtent - surfaceExtent) / 2;
  }

  InputRect panelInputRectForSurface(
      std::uint32_t anchor, std::int32_t marginTop, std::int32_t marginRight, std::int32_t marginBottom,
      std::int32_t marginLeft, std::int32_t outputWidth, std::int32_t outputHeight, std::uint32_t surfaceWidth,
      std::uint32_t surfaceHeight, std::int32_t insetX, std::int32_t insetY, std::uint32_t panelWidth,
      std::uint32_t panelHeight
  ) {
    const auto resolvedSurfaceWidth = static_cast<std::int32_t>(surfaceWidth);
    const auto resolvedSurfaceHeight = static_cast<std::int32_t>(surfaceHeight);
    const auto surfaceX = anchoredSurfaceOrigin(
        anchor, LayerShellAnchor::Left, LayerShellAnchor::Right, marginLeft, marginRight, outputWidth,
        resolvedSurfaceWidth
    );
    const auto surfaceY = anchoredSurfaceOrigin(
        anchor, LayerShellAnchor::Top, LayerShellAnchor::Bottom, marginTop, marginBottom, outputHeight,
        resolvedSurfaceHeight
    );
    return InputRect{surfaceX + insetX, surfaceY + insetY, static_cast<int>(panelWidth), static_cast<int>(panelHeight)};
  }

  // Resolves the bar a panel should attach to / position relative to.
  // `shell.panel_anchor_bar` wins when set; otherwise `barName` is the opening
  // source bar. A named bar that does not exist fails loudly (nullopt).
  // Active bar instances are authoritative because temporary IPC state lives
  // there. Without an active instance, retain the configured bar so a panel can
  // use its floating or center-screen placement.
  std::optional<BarConfig> resolvePanelBarConfig(
      ConfigService* configService, CompositorPlatform* platform, wl_output* output,
      const std::function<std::optional<BarConfig>(wl_output*, std::string_view)>& barConfigProvider,
      std::string_view barName = {}
  ) {
    if (configService == nullptr || bars(configService->config()).empty()) {
      return BarConfig{};
    }

    const auto& bars = ::bars(configService->config());
    const std::string_view panelAnchorBar = configService->config().shell.panelAnchorBar;
    const std::string_view effectiveName = !panelAnchorBar.empty() ? panelAnchorBar : barName;

    const WaylandOutput* wlOutput = nullptr;
    if (platform != nullptr && output != nullptr) {
      wlOutput = platform->findOutputByWl(output);
    }

    const auto resolve = [wlOutput, configService](const BarConfig& bar) {
      return wlOutput != nullptr
          ? barForOutput(bar, *wlOutput, accessibilitySettings(configService->config()).uiScale)
          : bar;
    };
    const auto runtimeConfig = [&](std::string_view name) -> std::optional<BarConfig> {
      if (!barConfigProvider || output == nullptr) {
        return std::nullopt;
      }
      return barConfigProvider(output, name);
    };

    if (!effectiveName.empty()) {
      for (const auto& bar : bars) {
        if (bar.name != effectiveName) {
          continue;
        }
        if (auto runtime = runtimeConfig(effectiveName); runtime.has_value()) {
          return runtime;
        }
        BarConfig resolved = resolve(bar);
        if (!resolved.enabled) {
          kLog.warn("panel: bar \"{}\" is disabled on this output; opening without bar attachment", effectiveName);
        }
        return resolved;
      }
      kLog.error("panel: bar \"{}\" not found (source bar or shell.panel_anchor_bar)", effectiveName);
      return std::nullopt;
    }

    if (auto runtime = runtimeConfig({}); runtime.has_value()) {
      return runtime;
    }
    for (const auto& bar : bars) {
      BarConfig resolved = resolve(bar);
      if (resolved.enabled) {
        return resolved;
      }
    }

    // Bar-less output: keep opening panels on floating surfaces rather than aborting.
    return resolve(bars.front());
  }

  bool hasMultipleEnabledBarsOnEdge(
      ConfigService* configService, CompositorPlatform* platform, wl_output* output, std::string_view position
  ) {
    if (configService == nullptr || position.empty()) {
      return false;
    }

    const WaylandOutput* wlOutput = nullptr;
    if (platform != nullptr && output != nullptr) {
      wlOutput = platform->findOutputByWl(output);
    }

    std::size_t count = 0;
    for (const auto& bar : bars(configService->config())) {
      const BarConfig resolved = wlOutput != nullptr
          ? barForOutput(bar, *wlOutput, accessibilitySettings(configService->config()).uiScale)
          : bar;
      if (!resolved.enabled || resolved.position != position) {
        continue;
      }
      ++count;
      if (count > 1) {
        return true;
      }
    }
    return false;
  }

  [[nodiscard]] float panelRevealContentOpacity(float reveal) {
    const float v = std::clamp(reveal, 0.0F, 1.0F);
    if (v <= 0.15F) {
      return 0.0F;
    }
    return std::clamp((v - 0.15F) / 0.85F, 0.0F, 1.0F);
  }

  [[nodiscard]] AttachedRevealDirection
  detachedRevealDirection(std::string_view panelPosition, std::string_view barPosition) {
    if (panelPosition == "top_left" || panelPosition == "top_center" || panelPosition == "top_right") {
      return AttachedRevealDirection::Down;
    }
    if (panelPosition == "bottom_left" || panelPosition == "bottom_center" || panelPosition == "bottom_right") {
      return AttachedRevealDirection::Up;
    }
    if (panelPosition == "center_left") {
      return AttachedRevealDirection::Right;
    }
    if (panelPosition == "center_right") {
      return AttachedRevealDirection::Left;
    }
    if (panelPosition == "center") {
      return AttachedRevealDirection::Down;
    }
    return attached_panel::revealDirection(barPosition);
  }

  // Floating screen position for a built-in panel (one of kPanelPositions).
  // "auto" = bar-relative (and the default for any non-built-in panel).
  [[nodiscard]] std::string resolvePanelPosition(const ConfigService* configService, std::string_view panelId);

  // Configured position when there is one, else the panel's own; plugin panels always choose their own.
  [[nodiscard]] std::string
  effectivePanelPosition(const ConfigService* configService, std::string_view panelId, const Panel& panel) {
    if (panelId.contains(':')) {
      return panel.panelScreenPosition();
    }
    std::string configured = resolvePanelPosition(configService, panelId);
    return configured == "auto" ? panel.panelScreenPosition() : configured;
  }

  std::string resolvePanelPosition(const ConfigService* configService, std::string_view panelId) {
    if (configService == nullptr) {
      return "auto";
    }
    const auto& pc = configService->config().shell.panel;
    if (panelId == "launcher") {
      return pc.launcherPosition;
    }
    if (panelId == "clipboard" || panelId == "polkit") {
      return "center";
    }
    return "auto";
  }

  [[nodiscard]] bool usesConfiguredFloatingLayer(std::string_view panelId) {
    return panelId == "clipboard"
        || panelId == "control-center"
        || panelId == "launcher"
        || panelId == "setup-wizard"
        || panelId == "wallpaper";
  }

  [[nodiscard]] LayerShellLayer
  resolveFloatingPanelLayer(std::string_view panelId, const Panel& panel) {
    if (usesConfiguredFloatingLayer(panelId)) {
      return LayerShellLayer::Overlay;
    }
    return panel.layer();
  }

  // Saved gestures, scripts and restart handoffs still name the notification center and the calendar by their old
  // Control Center pages: the panel that page moved to.
  [[nodiscard]] std::optional<std::string> movedPagePanel(std::string_view panelId, std::string_view context) {
    if (panelId != "control-center") {
      return std::nullopt;
    }
    if (context == "detail-notifications" || context == "notifications") {
      return "notification-center";
    }
    if (context == "calendar") {
      return "calendar";
    }
    return std::nullopt;
  }

  // The panel's leading x for a request anchored at its centre or its trailing edge.
  [[nodiscard]] float panelLeftFromAnchor(const PanelOpenRequest& request, float panelWidth) {
    return request.anchorX - panelWidth * (request.anchorAlign == PanelAnchorAlign::End ? 1.0F : 0.5F);
  }

  [[nodiscard]] bool openNearClickEnabledForPanel(const ConfigService* configService, std::string_view panelId) {
    // They hang under (or, at a bottom bar, above) their bar button (user, 2026-11-19: the NC opens where the bell
    // is; 2026-11-26: the calendar opens at the clock).
    if (panelId == "tray-drawer" || panelId == "notification-center" || panelId == "calendar" || panelId == "live" || panelId == "timer"
        || panelId == "stats") {
      return true;
    }
    if (configService == nullptr) {
      return false;
    }
    if (panelId == "control-center") {
      return configService->config().shell.panel.openNearClickControlCenter;
    }
    return false;
  }

  [[nodiscard]] bool
  openNearClickEnabled(const Panel* panel, std::string_view panelId, const ConfigService* configService) {
    if (panelId.contains(':')) {
      if (panel == nullptr) {
        return false;
      }
      const bool pinned = panel->panelPlacement() == PanelPlacement::Floating
          && panel->panelScreenPosition() != "auto"
          && panel->panelScreenPosition() != "center";
      return !pinned && panel->panelOpenNearClick();
    }
    return openNearClickEnabledForPanel(configService, panelId);
  }

} // namespace

PanelManager::PanelManager() : m_animationPool{std::make_shared<AnimationManager>(), std::make_shared<AnimationManager>()} {
  s_instance = this;
  m_animations = m_animationPool[0];
  resetSheet();
}

PanelManager::~PanelManager() {
  m_persistentHost.setPanelClosedCallback(nullptr);
  // Their surfaces unregister with this manager too.
  m_persistentHost.closeAll();
  // A popup's dismiss callback calls back into this manager; it must run before the panels and s_instance go.
  if (m_activePopup != nullptr) {
    m_activePopup->close();
  }
  // The popups of a sheet unregister with this manager too.
  for (PanelSheet* sheet : {static_cast<PanelSheet*>(this), m_parked.get()}) {
    if (sheet != nullptr) {
      sheet->m_selectPopup.reset();
      sheet->m_panelMenu.reset();
    }
  }
  if (s_instance == this) {
    s_instance = nullptr;
  }
}

PanelManager& PanelManager::instance() { return *s_instance; }

PanelManager* PanelManager::current() noexcept { return s_instance; }

WaylandConnection* PanelManager::wayland() const noexcept {
  return m_platform != nullptr ? &m_platform->wayland() : nullptr;
}

namespace {
  // "control-center" -> "Control center": the window name a screen reader announces.
  std::string panelAccessibleTitle(std::string title) {
    std::ranges::replace(title, '-', ' ');
    if (!title.empty()) {
      title[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(title[0])));
    }
    return title;
  }
} // namespace

void PanelManager::initialize(CompositorPlatform& platform, ConfigService* config, RenderContext* renderContext) {
  m_glassPaletteConn = paletteChanged().connect([this] {
    if (isOpen()) {
      refreshSheet();
    }
  });
  m_glassToneConn = Style::glassChanged().connect([this] {
    if (isOpen()) {
      refreshSheet();
      sendSheetStroke();
    } else {
      showSheetInk();
    }
  });
  m_platform = &platform;
  m_platform->setOutputRemovedCallback([this](wl_output* output) { onOutputRemoved(output); });
  m_config = config;
  m_renderContext = renderContext;
  m_clickShield.initialize(platform.wayland());
  m_persistentHost.initialize(platform, config, renderContext, *this);
}

void PanelManager::setOpenSettingsWindowCallback(std::function<void(std::string, std::string)> callback) {
  m_openSettingsWindow = std::move(callback);
}

void PanelManager::setOpenWidgetSettingsCallback(std::function<void(std::string, std::string)> callback) {
  m_openWidgetSettings = std::move(callback);
}

void PanelManager::setOpenPluginSettingsCallback(std::function<bool(std::string)> callback) {
  m_openPluginSettings = std::move(callback);
}

void PanelManager::setCloseSettingsWindowCallback(std::function<void()> callback) {
  m_closeSettingsWindow = std::move(callback);
}

void PanelManager::setToggleSettingsWindowCallback(std::function<void(std::string, wl_output*, std::string)> callback) {
  m_toggleSettingsWindow = std::move(callback);
}

void PanelManager::setCloseDesktopWidgetsEditorCallback(std::function<void()> callback) {
  m_closeDesktopWidgetsEditor = std::move(callback);
}

void PanelManager::openSettingsWindow(std::string context, bool userInput, std::string activationToken) {
  const auto open = [this, context = std::move(context)](std::string token) {
    if (m_openSettingsWindow) {
      m_openSettingsWindow(context, std::move(token));
    }
  };
  // The token request names the panel's surface, so it goes out before the panel closes.
  const bool request = activationToken.empty() && userInput && settingsWindowOpen();
  if (request) {
    requestUserActivationToken(open);
  }
  if (isOpen() && !m_lifecycle.closing()) {
    closePanel();
  }
  if (!request) {
    open(std::move(activationToken));
  }
}

bool PanelManager::windowPanelOpen(const std::string& panelId) const {
  auto window = m_windowPanels.find(panelId);
  if (const auto alias = m_panelAliases.find(panelId); alias != m_panelAliases.end()) {
    window = m_windowPanels.find(alias->second.first);
  }
  return window != m_windowPanels.end() && window->second.isOpen && window->second.isOpen();
}

bool PanelManager::openPluginSettings(const std::string& pluginId) {
  if (!m_openPluginSettings) {
    return false;
  }
  if (isOpen() && !m_lifecycle.closing()) {
    closePanel();
  }
  return m_openPluginSettings(pluginId);
}

void PanelManager::closeSettingsWindow() {
  if (m_closeSettingsWindow) {
    m_closeSettingsWindow();
  }
}

void PanelManager::toggleSettingsWindow(
    std::string context, wl_output* output, bool userInput, std::string activationToken
) {
  const auto toggle = [this, context = std::move(context), output](std::string token) {
    if (m_toggleSettingsWindow) {
      m_toggleSettingsWindow(context, output, std::move(token));
    } else if (m_openSettingsWindow) {
      m_openSettingsWindow(context, std::move(token));
    }
  };
  // The token request names the panel's surface, so it goes out before the panel closes.
  const bool request = activationToken.empty() && userInput && settingsWindowOpen();
  if (request) {
    requestUserActivationToken(toggle);
  }
  if (isOpen() && !m_lifecycle.closing()) {
    closePanel();
  }
  if (!request) {
    toggle(std::move(activationToken));
  }
}

void PanelManager::setAttachedPanelGeometryCallback(
    std::function<void(wl_output*, std::string_view, std::optional<AttachedPanelGeometry>)> callback
) {
  m_attachedPanelGeometryCallback = std::move(callback);
}

void PanelManager::dropClickShield() { m_clickShield.deactivate(); }

void PanelManager::suspendInputForOutgoingDrag(wl_surface* origin) {
  if (origin == nullptr || origin != m_wlSurface || m_layerSurface == nullptr || m_lifecycle.closing()) return;
  dropClickShield();
  m_outgoingDragInputSuspended = true;
  m_layerSurface->setInputRegion({});
  // Apply the region without unmapping (which would cancel the drag), or waiting on a repaint.
  m_layerSurface->noteUncommittedCommand();
}

void PanelManager::setClickShieldExcludeRectsProvider(std::function<std::vector<InputRect>(wl_output*)> provider) {
  m_clickShieldExcludeRectsProvider = std::move(provider);
}

LayerShellLayer PanelManager::floatingLayer() const {
  return m_belowKeyboard && m_belowKeyboard() ? LayerShellLayer::Top
                                              : resolveFloatingPanelLayer(m_activePanelId, *m_activePanel);
}

void PanelManager::setFocusGrabBarSurfacesProvider(std::function<std::vector<wl_surface*>()> provider) {
  m_focusGrabBarSurfacesProvider = std::move(provider);
}

void PanelManager::setPanelClosedCallback(std::function<void()> callback) {
  m_panelClosedCallback = std::move(callback);
  m_persistentHost.setPanelClosedCallback([this] {
    if (m_panelClosedCallback) {
      m_panelClosedCallback();
    }
  });
}

void PanelManager::setPanelOpenedCallback(std::function<void()> callback) {
  m_panelOpenedCallback = std::move(callback);
}

void PanelManager::setPanelResizedCallback(std::function<void()> callback) {
  m_panelResizedCallback = std::move(callback);
}

void PanelManager::setAttachedPanelAvailabilityCallback(std::function<bool(wl_output*, std::string_view)> callback) {
  m_attachedPanelAvailabilityCallback = std::move(callback);
}

void PanelManager::setBarConfigProvider(
    std::function<std::optional<BarConfig>(wl_output*, std::string_view)> provider
) {
  m_barConfigProvider = std::move(provider);
}

void PanelManager::setAttachedPanelBarSettledCallback(std::function<bool(wl_output*, std::string_view)> callback) {
  m_attachedPanelBarSettledCallback = std::move(callback);
}

void PanelManager::setIslandSourceProvider(std::function<void(PanelOpenRequest&, std::string_view)> provider) {
  m_islandSourceProvider = std::move(provider);
}

void PanelManager::onAttachedBarRevealSettled(wl_output* output, std::string_view barName) {
  if (!m_attachedOpenAnimationPending || !isAttachedOpen() || m_output != output) {
    return;
  }
  if (!m_sourceBarName.empty() && !barName.empty() && m_sourceBarName != barName) {
    return;
  }
  startAttachedOpenAnimation();
  requestFrameTick();
}

void PanelManager::registerPanel(const std::string& id, PanelSlot<Panel>::Factory factory, PanelHosting hosting) {
  if (hosting == PanelHosting::Persistent) {
    m_persistentHost.registerPanel(id, PanelSlot<Panel>(std::move(factory)));
    return;
  }
  m_panels.insert_or_assign(id, PanelSlot<Panel>(std::move(factory)));
}

void PanelManager::registerPanel(const std::string& id, std::unique_ptr<Panel> content) {
  if (content != nullptr && content->isPersistent()) {
    m_persistentHost.registerPanel(id, PanelSlot<Panel>(std::move(content)));
    return;
  }
  m_panels.insert_or_assign(id, PanelSlot<Panel>(std::move(content)));
}

Panel* PanelManager::getOrBuildPanel(const std::string& id) {
  const auto it = m_panels.find(id);
  // The id and the slot stay put if the factory registers another panel; the iterator may not.
  return it != m_panels.end() ? it->second.build(it->first) : nullptr;
}

void PanelManager::stopBuildingPanels() {
  for (auto& entry : m_panels) {
    entry.second.seal();
  }
  m_persistentHost.stopBuildingPanels();
}

std::vector<std::pair<std::string, bool>> PanelManager::panelsBuilt() const {
  std::vector<std::pair<std::string, bool>> panels;
  for (const auto& [id, slot] : m_panels) {
    panels.emplace_back(id, slot.built() != nullptr);
  }
  m_persistentHost.appendPanelsBuilt(panels);
  std::ranges::sort(panels);
  return panels;
}

void PanelManager::unregisterPanel(const std::string& id) {
  if (m_persistentHost.hasPanel(id)) {
    m_persistentHost.unregisterPanel(id);
    return;
  }
  auto it = m_panels.find(id);
  if (it == m_panels.end()) {
    return;
  }
  if (m_parked != nullptr && m_parked->m_activePanelId == id) {
    endRetiring();
  }
  if (isOpenPanel(id)) {
    if (m_lifecycle.initializing()) {
      // initialize() is still on the stack and destroyPanel would free its surface: keep the
      // panel alive and destroy it from the main loop once the open has returned.
      m_retiredActivePanel = it->second.release();
      m_panels.erase(it);
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        if (m_activePanel != nullptr && m_activePanel == m_retiredActivePanel.get()) {
          m_destroy.advance();
          destroyPanel();
        }
        m_retiredActivePanel.reset();
      });
      return;
    }
    // A closing panel is still read by its close animation: destroy it now and cancel
    // the pending deferred destroy.
    m_destroy.advance();
    destroyPanel();
  }
  m_panels.erase(it);
}

void PanelManager::setPanelAlias(std::string from, std::string to, std::string context) {
  m_panelAliases[std::move(from)] = {std::move(to), std::move(context)};
}

void PanelManager::openPanel(const std::string& panelId, PanelOpenRequest request) {
  if (const auto moved = movedPagePanel(panelId, request.context)) {
    request.context = {};
    openPanel(*moved, request);
    return;
  }
  if (const auto alias = m_panelAliases.find(panelId); alias != m_panelAliases.end()) {
    request.context = alias->second.second;
    openPanel(alias->second.first, request);
    return;
  }
  if (const auto window = m_windowPanels.find(panelId); window != m_windowPanels.end()) {
    openWindowPanel(window->second, false, request);
    return;
  }
  if (m_lifecycle.initializing()) {
    m_lifecycle.apply(panel_lifecycle::Requested<PendingOpen>{PendingOpen{
        .panelId = panelId,
        .request = request,
        .context = std::string(request.context),
        .sourceBarName = std::string(request.sourceBarName),
    }});
    return;
  }
  // Built before this open changes anything: a constructor may call back into the manager.
  Panel* const panel = getOrBuildPanel(panelId);
  // tools/measure-launch.py reads this line: it has no poll delay, unlike the compositor commit probe.
  const auto logFirstFrame = [panelId, start = std::chrono::steady_clock::now()](Surface& surface) {
    surface.callOnNextPresent([panelId, start] {
      const std::chrono::duration<double, std::milli> ms = std::chrono::steady_clock::now() - start;
      kLog.info("panel \"{}\" open to first frame {:.1f} ms", panelId, ms.count());
    });
  };

  const bool reanchor = !m_lifecycle.closing() && targetsAnotherOutput(panelId, request.output);
  std::string carriedContext;
  bool continuingPage = false;
  if (reanchor) {
    const auto* target = m_platform != nullptr ? m_platform->findOutputByWl(request.output) : nullptr;
    if (target == nullptr || !target->hasUsableGeometry() || m_activePanel->outputPolicy() == Panel::OutputPolicy::Hold
        || m_activePopup != nullptr || m_attachedPopupCount != 0 || m_dialogCount != 0 || !m_focusGrabPopupSurfaces.empty()
        || (m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen()) || m_inputDispatcher.pointerCaptured()
        || !m_gestureTracker.expired()) {
      return;
    }
    if (request.context.empty()) {
      carriedContext = m_sceneRoot != nullptr ? m_activePanel->activeContext() : m_pendingOpenContext;
      request.context = carriedContext;
      continuingPage = m_sceneRoot != nullptr || m_activePanel->continuingPage();
    }
  }

  if (request.output == nullptr && m_platform != nullptr) {
    if (request.probedOutput != nullptr && m_platform->findOutputByWl(request.probedOutput) == nullptr) {
      return;
    }
    request.output = request.probedOutput != nullptr
        ? request.probedOutput
        : m_platform->focusedInteractiveOutput(std::chrono::milliseconds(1200));
    if (request.output == nullptr) {
      // No focus source resolved an output (e.g. a compositor with no focus
      // IPC/backend). Ask the compositor which output an unpinned surface lands
      // on — the focused one — then reopen with that concrete output so all the
      // normal placement (attached, bar-relative, per-output config) applies.
      // Falls back to the arbitrary first output if the probe times out.
      //
      // The open is deferred past this call, so the request's string_view fields
      // are copied into owned storage the continuation keeps alive.
      m_platform->probeFocusedOutput(
          [this, panelId, request, context = std::string(request.context),
           sourceBarName = std::string(request.sourceBarName)](wl_output* probed) mutable {
            request.probedOutput =
                probed != nullptr ? probed : m_platform->preferredInteractiveOutput(std::chrono::milliseconds(1200));
            if (request.probedOutput == nullptr) {
              return; // no usable output at all — nothing to open on.
            }
            request.context = context;
            request.sourceBarName = sourceBarName;
            openPanel(panelId, request);
          },
          std::chrono::milliseconds(250)
      );
      return;
    }
  }

  if (m_islandSourceProvider != nullptr && request.sourceSurface == nullptr && !request.hasAnchorPosition) {
    m_islandSourceProvider(request, panelId);
  }

  // Persistent panels live in their own host: opening one must leave the active
  // panel (and any other persistent panel) alone.
  if (m_persistentHost.hasPanel(panelId)) {
    m_persistentHost.open(panelId, request.output, request.context);
    return;
  }

  if (m_closeDesktopWidgetsEditor) {
    m_closeDesktopWidgetsEditor();
  }

  // Keep the old sheet until its destination bar resolves.
  if (!reanchor) {
    if (reopenReturning(panelId, request)) {
      return;
    }
    // One panel has one scene: its own next open cannot share the screen with it.
    if (isOpen() && m_activePanelId == panelId) {
      destroyPanelNow();
    } else if (isOpen()) {
      retirePanel();
    }
  }

  if (panel == nullptr) {
    kLog.warn("panel manager: unknown panel \"{}\"", panelId);
    return;
  }

  auto barConfigOpt =
      resolvePanelBarConfig(m_config, m_platform, request.output, m_barConfigProvider, request.sourceBarName);
  if (!barConfigOpt.has_value()) {
    return;
  }
  auto barConfig = std::move(*barConfigOpt);
  if (reanchor) {
    if (continuingPage && m_sceneRoot != nullptr) {
      m_activePanel->beforeOutputRetarget();
    }
    destroyPanelNow();
  }

  m_activePanel = panel;
  m_activePanelId = panelId;
  m_activePanel->setContentScale(shell::panel_surface::contentScale(m_config));
  m_pendingOpenContext = std::string(request.context);
  m_activePanel->setPendingOpenContext(request.context, continuingPage);

  auto panelWidth = static_cast<std::uint32_t>(m_activePanel->preferredWidth());
  auto panelHeight = static_cast<std::uint32_t>(m_activePanel->preferredHeight());
  // Only a native, detached panel that explicitly asks for a mode slot gets a larger backing surface.
  m_modeCard.reset();
  if (m_activePanel->panelPlacement() == PanelPlacement::Floating && m_platform != nullptr &&
      DskSurfaceClient::managerHasTint(m_platform->wayland().dskSurfaceManager())) {
    if (const auto slot = m_activePanel->modeCardSlotSize()) {
      m_modeCard = ModeCardSlot{
          .maxWidth = static_cast<std::int32_t>(slot->width), .maxHeight = static_cast<std::int32_t>(slot->height),
          .preferredWidth = static_cast<std::int32_t>(panelWidth), .preferredHeight = static_cast<std::int32_t>(panelHeight),
          .targetWidth = static_cast<std::int32_t>(panelWidth), .targetHeight = static_cast<std::int32_t>(panelHeight),
      };
      panelWidth = std::max(panelWidth, static_cast<std::uint32_t>(slot->width));
      panelHeight = std::max(panelHeight, static_cast<std::uint32_t>(slot->height));
    }
  }

  m_sourceBarName = barConfig.name;
  m_morphSource = request.sourceSurface;
  m_gestureTracker = request.tracker;
  m_gestureRange = request.trackerRange;
  m_commitTracker = request.commitTracker;
  m_growSourceOutput = request.sourceOutputRect;
  const bool isBottom = barConfig.position == "bottom";
  const bool isLeft = barConfig.position == "left";
  const bool isRight = barConfig.position == "right";
  // The morph starts from the island rect moved past the island to the sheet side: the sheet never draws over the bar.
  m_morphSourceRect = request.sourceRect;
  const float pastX = request.sourceRect[2] + Tokens::spaceChromeGap;
  const float pastY = request.sourceRect[3] + Tokens::spaceChromeGap;
  m_morphSourceRect[0] += isLeft ? pastX : (isRight ? -pastX : 0.0F);
  m_morphSourceRect[1] += (isLeft || isRight) ? 0.0F : (isBottom ? -pastY : pastY);
  const std::int32_t panelGap = m_config->config().shell.panel.floatingOffset;
  const auto screenPadding = static_cast<std::int32_t>(Style::spaceSm);

  std::int32_t resolvedOutputWidth = 0;
  std::int32_t resolvedOutputHeight = 0;
  shell::ChromeEdges chrome;
  if (m_platform != nullptr) {
    const auto* wlOutput = m_platform->findOutputByWl(request.output);
    if (wlOutput != nullptr && wlOutput->effectiveLogicalWidth() > 0) {
      resolvedOutputWidth = wlOutput->effectiveLogicalWidth();
    }
    if (wlOutput != nullptr && wlOutput->effectiveLogicalHeight() > 0) {
      resolvedOutputHeight = wlOutput->effectiveLogicalHeight();
    }
    if (wlOutput != nullptr) {
      chrome = shell::chromeEdges(m_config->config(), *wlOutput);
    }
  }
  // A sheet is never larger than what the bars and the dock leave free; what it holds scrolls.
  const std::int32_t edgeGap = std::max(screenPadding, panelGap);
  if (resolvedOutputWidth > 0) {
    panelWidth = std::min(
        panelWidth,
        static_cast<std::uint32_t>(std::max(1, resolvedOutputWidth - chrome.left - chrome.right - edgeGap * 2))
    );
  }
  if (resolvedOutputHeight > 0) {
    panelHeight = std::min(
        panelHeight,
        static_cast<std::uint32_t>(std::max(1, resolvedOutputHeight - chrome.top - chrome.bottom - edgeGap * 2))
    );
  }
  const std::int32_t outputWidth =
      resolvedOutputWidth > 0 ? resolvedOutputWidth : static_cast<std::int32_t>(panelWidth);
  const std::int32_t outputHeight =
      resolvedOutputHeight > 0 ? resolvedOutputHeight : static_cast<std::int32_t>(panelHeight);

  const auto clampMargin = [](float desired, std::int32_t panelSize, std::int32_t outputSize,
                              std::int32_t padding) -> std::int32_t {
    const std::int32_t maxValue = std::max(padding, outputSize - panelSize - padding);
    return static_cast<std::int32_t>(std::clamp(desired, static_cast<float>(padding), static_cast<float>(maxValue)));
  };

  const PanelPlacement activePlacement = m_activePanel->panelPlacement();
  // Fill sizing is floating-only (see Panel::fillsWidth): every other placement sizes the
  // surface from the panel's preferred extent.
  const bool floatingPlacement = activePlacement == PanelPlacement::Floating;
  const bool fillWidth = m_activePanel->fillsWidth() && floatingPlacement;
  // On a short output, a reserved card slot requests compositor work-area height instead of
  // sizing through the bar/dock. A tall output keeps the fixed maximum backing size, not a screen-height buffer.
  const bool fitModeSlot = m_modeCard && outputHeight < m_modeCard->maxHeight +
      static_cast<std::int32_t>(3.0F * Tokens::sizeControlXl * m_activePanel->contentScale());
  const bool fillHeight = (m_activePanel->fillsHeight() || fitModeSlot) && floatingPlacement;
  if (!floatingPlacement && (m_activePanel->fillsWidth() || m_activePanel->fillsHeight())) {
    kLog.warn(
        "panel manager: \"{}\" uses fill sizing, which only applies to floating placement; opening at its preferred "
        "size",
        panelId
    );
  }
  m_panelFillWidth = fillWidth;
  m_panelFillHeight = fillHeight;
  // A filled axis is sized by the compositor, so it cannot also follow the content.
  m_contentFit = ContentFit{.enabled = m_activePanel->fitsContentHeight() && !fillHeight};
  const std::string panelPosition = effectivePanelPosition(m_config, m_activePanelId, *m_activePanel);
  const AttachedRevealDirection detachedDirection = detachedRevealDirection(panelPosition, barConfig.position);
  // An island has no bar body to attach to: a panel opened from one floats under it (the bar
  // anchors the request on the island center) and grows out of it.
  const bool morphFromIsland = m_morphSource != nullptr && wayland() != nullptr && wayland()->dskSurfaceManager() != nullptr;
  const bool useScreenPosition =
      activePlacement == PanelPlacement::Floating && panelPosition != "auto" && panelPosition != "center";
  const bool useCenterScreenLayout = (activePlacement == PanelPlacement::Floating && panelPosition == "center")
      || (activePlacement == PanelPlacement::Attached
          && m_attachedPanelAvailabilityCallback != nullptr
          && !m_attachedPanelAvailabilityCallback(request.output, m_sourceBarName));
  const bool hangsFromAnchor =
      request.hasAnchorPosition && !(request.fromCenterLane && m_activePanel->centersWithCenterLane());
  const bool useFloatingAnchor = !useCenterScreenLayout
      && hangsFromAnchor
      && (morphFromIsland || openNearClickEnabled(m_activePanel, m_activePanelId, m_config));
  const auto barRect = resolveBarVisibleRect(barConfig, outputWidth, outputHeight);
  // A content-fitted slot reserves the panel's maximum height up front, so it must fit
  // on the panel's side of a horizontal bar; otherwise the placement clamps would push it
  // over the bar. Fixed-size panels keep their size and the clamps as before.
  if (m_contentFit.enabled && !useCenterScreenLayout && !isLeft && !isRight && barConfig.thickness > 0) {
    const std::int32_t room =
        isBottom ? barRect.top - panelGap - screenPadding : outputHeight - barRect.bottom - panelGap - screenPadding;
    panelHeight = std::min(panelHeight, static_cast<std::uint32_t>(std::max(1, room)));
  }
  // The sheet never grows past the output minus a bar row and a dock row (rulebook 9.16).
  if (m_contentFit.enabled) {
    const float chromeRows = 2.0F * Tokens::sizeControlXl * m_activePanel->contentScale();
    panelHeight = std::min(panelHeight, static_cast<std::uint32_t>(std::max(1.0F, static_cast<float>(outputHeight) - chromeRows)));
  }
  const bool pinsTop = useCenterScreenLayout && m_contentFit.enabled;
  const float centerTopInset = pinsTop ? m_activePanel->centerTopInset() : 0.0F;
  const auto centerTopY = static_cast<std::int32_t>(std::lround(
      centerTopInset > 0.0F ? centerTopInset
      : pinsTop             ? m_activePanel->centerTopFraction() * static_cast<float>(outputHeight)
                            : 0.0F
  ));
  if (centerTopY > 0) {
    panelHeight = std::min(
        panelHeight, static_cast<std::uint32_t>(std::max(1, outputHeight - centerTopY - chrome.bottom - edgeGap))
    );
  }
  // A top edge that keeps the whole sheet off the dock and the bars above and below.
  const auto inFreeRows = [&chrome, outputHeight, edgeGap, panelHeight](std::int32_t top) {
    const std::int32_t first = chrome.top + edgeGap;
    const std::int32_t last = outputHeight - chrome.bottom - edgeGap - static_cast<std::int32_t>(panelHeight);
    return std::clamp(top, first, std::max(first, last));
  };
  auto detachedShadowBleed =
      shell::panel_surface::bleed(m_activePanel->hasDecoration(), m_config->config().shell.shadow);
  // A morph from an island overshoots its clip into a transparent margin that the sheet fill extends over meanwhile.
  m_morphMarginX = morphFromIsland ? static_cast<std::int32_t>(std::ceil(kMorphMarginRatio * static_cast<float>(panelWidth))) : 0;
  m_morphMarginY = morphFromIsland ? static_cast<std::int32_t>(std::ceil(kMorphMarginRatio * static_cast<float>(panelHeight))) : 0;
  detachedShadowBleed.left = std::max(detachedShadowBleed.left, m_morphMarginX);
  detachedShadowBleed.right = std::max(detachedShadowBleed.right, m_morphMarginX);
  detachedShadowBleed.down = std::max(detachedShadowBleed.down, m_morphMarginY);
  // A bottom bar's sheet grows upward, so its overshoot needs the margin above the sheet.
  m_morphMarginUp = isBottom ? m_morphMarginY : 0;
  m_morphFromBottomBar = isBottom;
  detachedShadowBleed.up = std::max(detachedShadowBleed.up, m_morphMarginUp);
  const std::uint32_t detachedSurfaceWidth =
      shell::panel_surface::surfaceExtent(panelWidth, detachedShadowBleed.left, detachedShadowBleed.right);
  const std::uint32_t detachedSurfaceHeight =
      shell::panel_surface::surfaceExtent(panelHeight, detachedShadowBleed.up, detachedShadowBleed.down);
  const bool multipleBarsOnEdge =
      hasMultipleEnabledBarsOnEdge(m_config, m_platform, request.output, barConfig.position);
  const bool useReservedEdgePlacement = !useCenterScreenLayout
      && !useScreenPosition
      && multipleBarsOnEdge
      && shell::chromeReservesEdge(barConfig.hide)
      && barConfig.thickness > 0;
  const auto marginLeftFromAnchor = clampMargin(
      panelLeftFromAnchor(request, static_cast<float>(panelWidth)), static_cast<std::int32_t>(panelWidth), outputWidth,
      screenPadding
  );
  const auto marginTopFromAnchor = clampMargin(
      request.anchorY - static_cast<float>(panelHeight) * 0.5F, static_cast<std::int32_t>(panelHeight), outputHeight,
      screenPadding
  );

  // A sheet opened from a vertical bar's island sits 8 from the bar, its top edge at the island's top, clamped to the
  // output (rulebook 9.16): the slot sits as low as it can and the card follows the island inside it.
  constexpr std::int32_t kVerticalSheetGap = 8;
  const bool verticalIslandSheet = morphFromIsland && (isLeft || isRight) && request.hasAnchorPosition && m_contentFit.enabled
      && !useCenterScreenLayout && !useScreenPosition && !useReservedEdgePlacement;
  const std::int32_t slotTopForIsland = clampMargin(
      static_cast<float>(outputHeight), static_cast<std::int32_t>(panelHeight), outputHeight, screenPadding
  );
  const auto islandTopY = static_cast<std::int32_t>(std::lround(request.anchorY - request.sourceRect[3] * 0.5F));

  std::uint32_t standaloneAnchor = 0;
  std::int32_t standaloneMarginTop = 0;
  std::int32_t standaloneMarginRight = 0;
  std::int32_t standaloneMarginBottom = 0;
  std::int32_t standaloneMarginLeft = 0;
  if (!useCenterScreenLayout) {
    const std::int32_t barWidth = std::max(0, barRect.right - barRect.left);
    const std::int32_t barHeight = std::max(0, barRect.bottom - barRect.top);
    const auto centeredAlongBarX = clampMargin(
        static_cast<float>(barRect.left) + (static_cast<float>(barWidth) - static_cast<float>(panelWidth)) * 0.5F,
        static_cast<std::int32_t>(panelWidth), outputWidth, screenPadding
    );
    const auto centeredAlongBarY = clampMargin(
        static_cast<float>(barRect.top) + (static_cast<float>(barHeight) - static_cast<float>(panelHeight)) * 0.5F,
        static_cast<std::int32_t>(panelHeight), outputHeight, screenPadding
    );

    if (useScreenPosition) {
      // Pinned to a screen edge/corner, independent of the bar.
      const auto sp = shell::screenPositionAnchor(panelPosition, panelGap);
      standaloneAnchor = sp.anchor;
      standaloneMarginTop = sp.marginTop;
      standaloneMarginRight = sp.marginRight;
      standaloneMarginBottom = sp.marginBottom;
      standaloneMarginLeft = sp.marginLeft;
    } else if (useReservedEdgePlacement) {
      if (isLeft) {
        standaloneAnchor = LayerShellAnchor::Left | LayerShellAnchor::Top;
        standaloneMarginLeft = panelGap;
        standaloneMarginTop = useFloatingAnchor ? marginTopFromAnchor : centeredAlongBarY;
      } else if (isRight) {
        standaloneAnchor = LayerShellAnchor::Right | LayerShellAnchor::Top;
        standaloneMarginRight = panelGap;
        standaloneMarginTop = useFloatingAnchor ? marginTopFromAnchor : centeredAlongBarY;
      } else if (isBottom) {
        standaloneAnchor = LayerShellAnchor::Bottom | LayerShellAnchor::Left;
        standaloneMarginBottom = panelGap;
        standaloneMarginLeft = useFloatingAnchor ? marginLeftFromAnchor : centeredAlongBarX;
      } else {
        standaloneAnchor = LayerShellAnchor::Top | LayerShellAnchor::Left;
        standaloneMarginTop = panelGap;
        standaloneMarginLeft = useFloatingAnchor ? marginLeftFromAnchor : centeredAlongBarX;
      }
    } else {
      standaloneAnchor = LayerShellAnchor::Top | LayerShellAnchor::Left;
      if (isLeft) {
        standaloneMarginLeft = clampMargin(
            static_cast<float>(barRect.right + (verticalIslandSheet ? kVerticalSheetGap : panelGap)),
            static_cast<std::int32_t>(panelWidth), outputWidth, screenPadding
        );
        standaloneMarginTop = verticalIslandSheet ? slotTopForIsland
            : useFloatingAnchor                   ? marginTopFromAnchor
                                                  : centeredAlongBarY;
      } else if (isRight) {
        standaloneMarginLeft = clampMargin(
            static_cast<float>(
                barRect.left - static_cast<std::int32_t>(panelWidth) - (verticalIslandSheet ? kVerticalSheetGap : panelGap)
            ),
            static_cast<std::int32_t>(panelWidth), outputWidth, screenPadding
        );
        standaloneMarginTop = verticalIslandSheet ? slotTopForIsland
            : useFloatingAnchor                   ? marginTopFromAnchor
                                                  : centeredAlongBarY;
      } else if (isBottom) {
        standaloneMarginTop = clampMargin(
            static_cast<float>(barRect.top - static_cast<std::int32_t>(panelHeight) - panelGap),
            static_cast<std::int32_t>(panelHeight), outputHeight, screenPadding
        );
        standaloneMarginLeft = useFloatingAnchor ? marginLeftFromAnchor : centeredAlongBarX;
      } else {
        standaloneMarginTop = clampMargin(
            static_cast<float>(barRect.bottom + panelGap), static_cast<std::int32_t>(panelHeight), outputHeight,
            screenPadding
        );
        standaloneMarginLeft = useFloatingAnchor ? marginLeftFromAnchor : centeredAlongBarX;
      }
    }
    // Beside a vertical bar nothing else keeps a tall sheet off the dock.
    if (!useScreenPosition && (isLeft || isRight)) {
      standaloneMarginTop = inFreeRows(standaloneMarginTop);
    }
  }
  // Which slot edge a content-fitted card keeps: the one this placement anchors to.
  CardAlign detachedCardAlign = CardAlign::Start;
  if (useCenterScreenLayout) {
    detachedCardAlign = centerTopY > 0 ? CardAlign::Start : CardAlign::Center;
  } else if (useScreenPosition) {
    const bool anchoredTop = (standaloneAnchor & LayerShellAnchor::Top) != 0;
    const bool anchoredBottom = (standaloneAnchor & LayerShellAnchor::Bottom) != 0;
    detachedCardAlign = anchoredTop == anchoredBottom ? CardAlign::Center
        : anchoredTop                                 ? CardAlign::Start
                                                      : CardAlign::End;
  } else if (isBottom) {
    detachedCardAlign = CardAlign::End;
  } else if (verticalIslandSheet) {
    detachedCardAlign = CardAlign::Island;
  } else if (isLeft || isRight) {
    detachedCardAlign = CardAlign::Center;
  }

  if (useCenterScreenLayout) {
    standaloneAnchor = LayerShellAnchor::Top | LayerShellAnchor::Left;
    standaloneMarginLeft = (outputWidth - static_cast<std::int32_t>(panelWidth)) / 2 - detachedShadowBleed.left;
    standaloneMarginTop =
        inFreeRows(centerTopY > 0 ? centerTopY : (outputHeight - static_cast<std::int32_t>(panelHeight)) / 2)
        - detachedShadowBleed.up;
  } else {
    if ((standaloneAnchor & LayerShellAnchor::Left) != 0) {
      standaloneMarginLeft -= detachedShadowBleed.left;
    } else if ((standaloneAnchor & LayerShellAnchor::Right) != 0) {
      standaloneMarginRight -= detachedShadowBleed.right;
    }
    if ((standaloneAnchor & LayerShellAnchor::Top) != 0) {
      standaloneMarginTop -= detachedShadowBleed.up;
    } else if ((standaloneAnchor & LayerShellAnchor::Bottom) != 0) {
      standaloneMarginBottom -= detachedShadowBleed.down;
    }
  }

  InputRect detachedPanelInputRect = panelInputRectForSurface(
      standaloneAnchor, standaloneMarginTop, standaloneMarginRight, standaloneMarginBottom, standaloneMarginLeft,
      outputWidth, outputHeight, detachedSurfaceWidth, detachedSurfaceHeight, detachedShadowBleed.left,
      detachedShadowBleed.up, panelWidth, panelHeight
  );

  // Single-bar detached panels are placed relative to the bar's config edge. Honor
  // other surfaces' exclusive zones (exclusive_zone = 0 below) and anchor to the
  // bar's reserved edge so the panel tracks the bar's real on-screen position;
  // subtract the bar's own reservation on the main axis to avoid double-counting.
  // Reproduces the prior absolute placement when nothing else reserves space.
  const bool useBarRelativeDetached = !useCenterScreenLayout && !useScreenPosition && !useReservedEdgePlacement;
  if (useBarRelativeDetached) {
    const std::int32_t barReserved =
        shell::chromeReservesEdge(barConfig.hide) ? reservedBarEdgeDistance(barConfig, m_config->config().shell.shadow)
                                                  : 0;
    const auto sw = static_cast<std::int32_t>(detachedSurfaceWidth);
    const auto sh = static_cast<std::int32_t>(detachedSurfaceHeight);
    if (isBottom) {
      standaloneAnchor = LayerShellAnchor::Bottom | LayerShellAnchor::Left;
      standaloneMarginBottom = outputHeight - sh - standaloneMarginTop - barReserved;
      standaloneMarginTop = 0;
    } else if (isRight) {
      standaloneAnchor = LayerShellAnchor::Top | LayerShellAnchor::Right;
      standaloneMarginRight = outputWidth - sw - standaloneMarginLeft - barReserved;
      standaloneMarginLeft = 0;
    } else if (isLeft) {
      standaloneMarginLeft -= barReserved;
    } else {
      standaloneMarginTop -= barReserved;
    }
  }

  // A panel in the right half of a horizontal bar keeps its right inset when something reserves the left edge.
  if (!isLeft && !isRight && !useCenterScreenLayout && !useScreenPosition && !fillWidth
      && (standaloneAnchor & LayerShellAnchor::Left) != 0) {
    if (const auto margin = shell::panel_edge_placement::rightMargin(
            outputWidth, standaloneMarginLeft, static_cast<std::int32_t>(detachedSurfaceWidth),
            detachedPanelInputRect.x, static_cast<std::int32_t>(panelWidth)
        )) {
      standaloneAnchor = (standaloneAnchor & ~LayerShellAnchor::Left) | LayerShellAnchor::Right;
      standaloneMarginLeft = 0;
      standaloneMarginRight = *margin;
    }
  }

  // A filled axis dual-anchors the surface with a requested size of 0: the
  // compositor assigns the extent, subtracting every exclusive zone on the
  // output (all bars and any third-party client) — the shell never computes
  // the work area itself. Margins keep the screen padding around the visible
  // body (the shadow bleed sits outside the padding); they override whatever
  // the placement branches above computed on that axis. The default size is
  // only the fallback if the compositor assigns nothing.
  std::uint32_t requestedSurfaceWidth = detachedSurfaceWidth;
  std::uint32_t requestedSurfaceHeight = detachedSurfaceHeight;
  std::uint32_t fallbackSurfaceWidth = detachedSurfaceWidth;
  std::uint32_t fallbackSurfaceHeight = detachedSurfaceHeight;
  if (fillWidth) {
    standaloneAnchor |= LayerShellAnchor::Left | LayerShellAnchor::Right;
    standaloneMarginLeft = screenPadding - detachedShadowBleed.left;
    standaloneMarginRight = screenPadding - detachedShadowBleed.right;
    requestedSurfaceWidth = 0;
    fallbackSurfaceWidth =
        static_cast<std::uint32_t>(std::max(1, outputWidth - standaloneMarginLeft - standaloneMarginRight));
    detachedPanelInputRect.x = screenPadding;
    detachedPanelInputRect.width = std::max(1, outputWidth - screenPadding * 2);
  }
  if (fillHeight) {
    standaloneAnchor |= LayerShellAnchor::Top | LayerShellAnchor::Bottom;
    standaloneMarginTop = screenPadding - detachedShadowBleed.up;
    standaloneMarginBottom = screenPadding - detachedShadowBleed.down;
    requestedSurfaceHeight = 0;
    fallbackSurfaceHeight =
        static_cast<std::uint32_t>(std::max(1, outputHeight - standaloneMarginTop - standaloneMarginBottom));
    detachedPanelInputRect.y = screenPadding;
    detachedPanelInputRect.height = std::max(1, outputHeight - screenPadding * 2);
  }

  // It keeps the island's glass, as an attached panel keeps the bar's.
  m_islandBackgroundOpacity = morphFromIsland && m_activePanel->inheritsBarBackgroundOpacity()
      ? std::optional<float>{Style::islandGlass().tint}
      : std::nullopt;
  const bool useAttachedPlacement = activePlacement == PanelPlacement::Attached
      && !morphFromIsland
      && (m_attachedPanelAvailabilityCallback == nullptr
          || m_attachedPanelAvailabilityCallback(request.output, m_sourceBarName))
      && barConfig.thickness > 0
      && outputWidth > 0
      && outputHeight > 0;
  const LayerShellLayer floatingPanelLayer = floatingLayer();
  const LayerShellLayer panelLayer =
      useAttachedPlacement ? attachedPanelLayerFromBarSetting(barConfig.layer) : floatingPanelLayer;
  m_panelLayer = panelLayer;
  if (useAttachedPlacement && m_attachedPanelStateCallback) {
    // Before either surface commits, so the bar and its attached panel enter the same layer together.
    m_attachedPanelStateCallback(request.output, m_sourceBarName, true);
  }

  const bool hasFocusGrab =
      m_platform != nullptr && m_platform->focusGrabService() != nullptr && m_platform->focusGrabService()->available();
  // Neither outside-click mechanism works for a panel that must not take keyboard
  // focus: the click shield swallows the click meant for the app below, and the
  // compositor focus grab takes the keyboard.
  const bool wantsOutsideDismiss =
      m_activePanel->dismissOnOutsideClick() && m_activePanel->keyboardMode() != LayerShellKeyboard::None;
  // Two plans: the attached branch falls back to the standalone surface when its
  // layer-shell init fails, and that surface is placed detached.
  const PanelKeyboardPlan keyboardPlan =
      resolvePanelKeyboardPlan(m_activePanel->keyboardMode(), hasFocusGrab, hasFocusGrab && wantsOutsideDismiss, false);
  const PanelKeyboardPlan attachedKeyboardPlan =
      resolvePanelKeyboardPlan(m_activePanel->keyboardMode(), hasFocusGrab, hasFocusGrab && wantsOutsideDismiss, true);

  if (wantsOutsideDismiss) {
    activateClickShield(panelLayer);
  }

  InputRect openingRect{detachedShadowBleed.left, detachedShadowBleed.up, static_cast<int>(panelWidth),
                        static_cast<int>(panelHeight)};
  if (m_modeCard) {
    m_modeCard->bleedLeft = openingRect.x;
    m_modeCard->bleedTop = openingRect.y;
    m_modeCard->anchorX = panelPosition.ends_with("_left") ? 0.0F : panelPosition.ends_with("_right") ? 1.0F : 0.5F;
    m_modeCard->anchorY = detachedCardAlign == CardAlign::End ? 1.0F : detachedCardAlign == CardAlign::Center ? 0.5F : 0.0F;
    const int width = std::min(m_modeCard->preferredWidth, openingRect.width);
    const int height = std::min(m_modeCard->preferredHeight, openingRect.height);
    openingRect.x += static_cast<int>(std::lround((openingRect.width - width) * m_modeCard->anchorX));
    openingRect.y += static_cast<int>(std::lround((openingRect.height - height) * m_modeCard->anchorY));
    openingRect.width = width;
    openingRect.height = height;
  }

  auto surfaceConfig = LayerSurfaceConfig{
      .nameSpace = "andromeda-panel",
      .layer = floatingPanelLayer,
      .anchor = standaloneAnchor,
      .width = requestedSurfaceWidth,
      .height = requestedSurfaceHeight,
      // Floating panels at the center position ignore exclusive zones; filled axes
      // must respect them so the compositor subtracts bars and other clients.
      .exclusiveZone = useCenterScreenLayout && !fillWidth && !fillHeight ? -1 : 0,
      .marginTop = standaloneMarginTop,
      .marginRight = standaloneMarginRight,
      .marginBottom = standaloneMarginBottom,
      .marginLeft = standaloneMarginLeft,
      .keyboard = keyboardPlan.initial,
      .defaultWidth = fallbackSurfaceWidth,
      .defaultHeight = fallbackSurfaceHeight,
      .prewarmBlur = true,
      .opening = OpeningGlass{.role = sheetRole(), .rect = openingRect},
  };

  const auto configureSurfaceCallbacks = [this](Surface& surface) {
    surface.setRenderContext(m_renderContext);
    surface.setConfigureCallback(onSheet([this](std::uint32_t /*width*/, std::uint32_t /*height*/) {
      if (m_surface != nullptr) {
        m_surface->requestLayout();
      }
    }));
    surface.setPrepareFrameCallback(onSheet([this](bool needsUpdate, bool needsLayout) {
      prepareFrame(needsUpdate, needsLayout);
    }));
    surface.setFrameTickCallback(onSheet([this](float deltaMs) {
      startAttachedOpenAnimation();
      if (m_activePanel != nullptr && !m_retiring) {
        m_activePanel->onFrameTick(deltaMs);
      }
    }));
    // Not in the tick or prepareFrame: a redraw from idle (the first step of a swipe) runs neither, and the glass shapes
    // go with the pieces in the same commit.
    surface.setBeforePresentCallback([sync = onSheet([this] { syncGlassPieces(false); })] {
      sync();
      return false;
    });
    surface.setAnimationManager(m_animations.get());
    // The compositor closes the panel with its output.
    m_layerSurface->setClosedCallback([this, id = m_sheetId] {
      if (id == m_sheetId) {
        destroyPanelNow();
      } else if (m_parked != nullptr && m_parked->m_sheetId == id) {
        endRetiring();
      }
    });
  };

  if (useAttachedPlacement) {
    const std::string_view barPosition = barConfig.position;
    const bool barIsBottom = barPosition == "bottom";
    const bool barIsLeft = barPosition == "left";
    const bool barIsRight = barPosition == "right";
    const bool barIsVertical = barIsLeft || barIsRight;

    const float scale = m_activePanel->contentScale();
    const float cornerRadius = Style::scaledRadiusXl(scale);
    const auto& shadowConfig = m_config->config().shell.shadow;
    const auto shadowBleed = ui::surface_shadow::bleed(m_activePanel->hasDecoration(), shadowConfig);
    const auto cornerOutset = static_cast<std::int32_t>(std::ceil(cornerRadius));

    // Cross-axis outset wraps the concave-corner overhang and shadow bleed.
    // Main-axis bleed extends only away from the bar edge.
    std::int32_t crossOutsetStart = 0;
    std::int32_t crossOutsetEnd = 0;
    std::int32_t mainBleedAway = 0;
    if (barIsVertical) {
      crossOutsetStart = std::max(shadowBleed.up, shadowBleed.down) + cornerOutset + 2;
      crossOutsetEnd = crossOutsetStart;
      mainBleedAway = (barIsLeft ? shadowBleed.right : shadowBleed.left) + 2;
    } else {
      crossOutsetStart = std::max(shadowBleed.left, shadowBleed.right) + cornerOutset + 2;
      crossOutsetEnd = crossOutsetStart;
      mainBleedAway = (barIsBottom ? shadowBleed.up : shadowBleed.down) + 2;
    }

    const auto crossPad = static_cast<std::uint32_t>(std::max(0, crossOutsetStart + crossOutsetEnd));
    const auto mainPad = static_cast<std::uint32_t>(std::max(0, mainBleedAway));
    const std::uint32_t surfaceWidth = barIsVertical ? (panelWidth + mainPad) : (panelWidth + crossPad);
    const std::uint32_t surfaceHeight = barIsVertical ? (panelHeight + crossPad) : (panelHeight + mainPad);

    // Bar visible rect in screen coords, derived from BarConfig + output dimensions.
    const std::int32_t mEnds = std::max(0, barConfig.marginEnds);
    const std::int32_t barLeft = barRect.left;
    const std::int32_t barTop = barRect.top;
    const std::int32_t barRight = barRect.right;
    const std::int32_t barBottom = barRect.bottom;

    // Place panel along bar main axis using click anchor or center fallback.
    // Inset from bar end equals barR plus panelR for concave cutout nesting.
    const auto computeTotalInset = [&](float barR) -> std::int32_t {
      return static_cast<std::int32_t>(std::ceil(barR + cornerRadius));
    };
    // Bar corner radii at the attachment edge.
    const auto barRStart = static_cast<float>(
        barIsVertical ? (barIsLeft ? barConfig.radiusTopRight : barConfig.radiusTopLeft)
                      : (barIsBottom ? barConfig.radiusTopLeft : barConfig.radiusBottomLeft)
    );
    const auto barREnd = static_cast<float>(
        barIsVertical ? (barIsLeft ? barConfig.radiusBottomRight : barConfig.radiusBottomLeft)
                      : (barIsBottom ? barConfig.radiusTopRight : barConfig.radiusBottomRight)
    );
    const auto totalStartInset = computeTotalInset(barRStart);
    const auto totalEndInset = computeTotalInset(barREnd);
    constexpr std::int32_t panelOverlap = 1;
    std::int32_t visualX = 0;
    std::int32_t visualY = 0;
    const bool useAnchorForAttached =
        hangsFromAnchor && openNearClickEnabled(m_activePanel, m_activePanelId, m_config);
    // A position on the bar's own edge aligns the panel to that end of the bar, at the
    // same inset bound the click anchor clamps to; anything else stays bar-centered.
    const auto attachedAlign = shell::attachedPositionAlign(panelPosition, barPosition);
    const auto alongBar = [&](std::int32_t minPos, std::int32_t maxPos, std::int32_t centered, std::int32_t desired) {
      if (useAnchorForAttached) {
        return std::clamp(desired, minPos, maxPos);
      }
      if (attachedAlign.start) {
        return minPos;
      }
      if (attachedAlign.end) {
        return maxPos;
      }
      return centered;
    };
    if (barIsVertical) {
      const auto minY = barTop + totalStartInset;
      const auto maxY = std::max(minY, barBottom - static_cast<std::int32_t>(panelHeight) - totalEndInset);
      const auto centeredY = barTop + (barBottom - barTop - static_cast<std::int32_t>(panelHeight)) / 2;
      const auto desiredY =
          static_cast<std::int32_t>(std::lround(request.anchorY - static_cast<float>(panelHeight) * 0.5F));
      visualY = alongBar(minY, maxY, centeredY, desiredY);
      visualX = barIsLeft ? barRight - panelOverlap : barLeft - static_cast<std::int32_t>(panelWidth) + panelOverlap;
    } else {
      const auto minX = barLeft + totalStartInset;
      const auto maxX = std::max(minX, barRight - static_cast<std::int32_t>(panelWidth) - totalEndInset);
      const auto centeredX = barLeft + (barRight - barLeft - static_cast<std::int32_t>(panelWidth)) / 2;
      const auto desiredX =
          static_cast<std::int32_t>(std::lround(panelLeftFromAnchor(request, static_cast<float>(panelWidth))));
      visualX = alongBar(minX, maxX, centeredX, desiredX);
      visualY = barIsBottom ? barTop - static_cast<std::int32_t>(panelHeight) + panelOverlap : barBottom - panelOverlap;
    }

    // Surface origin: cross-axis outset on each side, main-axis bleed on the side opposite the bar.
    std::int32_t surfaceX = 0;
    std::int32_t surfaceY = 0;
    if (barIsVertical) {
      surfaceY = visualY - crossOutsetStart;
      surfaceX = barIsLeft ? visualX : visualX - mainBleedAway;
    } else {
      surfaceX = visualX - crossOutsetStart;
      surfaceY = barIsBottom ? visualY - mainBleedAway : visualY;
    }

    m_panelInsetX = visualX - surfaceX;
    m_panelInsetY = visualY - surfaceY;
    m_panelVisualWidth = panelWidth;
    m_panelVisualHeight = panelHeight;
    m_attachedBackgroundOpacity = m_activePanel->inheritsBarBackgroundOpacity()
        ? Style::islandGlass().tint
        : m_activePanel->attachedBackgroundOpacityOverride();
    m_attachedRevealProgress = 0.0F;
    m_attachedRevealDirection = attached_panel::revealDirection(barPosition);
    m_keyboardRelaxTimer.stop();
    m_attachedBarPosition = std::string(barPosition);
    m_attachedToBar = true;

    // Convert panel screen coords to bar-surface-local coords for shadow exclusion.
    // Bar surface origin sits one shadow bleed inset from the visible bar top-left,
    // plus the screen-edge concave flare: those corners push the surface further into
    // the end margin, and computeBarSurfaceSpec folds the same inset into its start
    // margin. Omitting it here drifts the exclusion rect along the main axis.
    const auto barShadowBleed = barSurfaceBleed(barConfig, shadowConfig);
    const auto barConcave = barConcaveShape(barConfig);
    const auto concaveStartInset = static_cast<std::int32_t>(
        std::ceil(std::max(0.0F, barIsVertical ? barConcave.logicalInset.top : barConcave.logicalInset.left))
    );
    std::int32_t barSurfaceLocalVisualX;
    std::int32_t barSurfaceLocalVisualY;
    if (barIsVertical) {
      barSurfaceLocalVisualY = visualY - (barTop - std::min(mEnds, barShadowBleed.up + concaveStartInset));
      const std::int32_t barSurfaceOriginX =
          barIsLeft ? std::max(0, barLeft - barShadowBleed.left) : barLeft - barShadowBleed.left;
      barSurfaceLocalVisualX = visualX - barSurfaceOriginX;
    } else {
      barSurfaceLocalVisualX = visualX - (barLeft - std::min(mEnds, barShadowBleed.left + concaveStartInset));
      const std::int32_t barSurfaceOriginY =
          barIsBottom ? barTop - barShadowBleed.up : std::max(0, barTop - barShadowBleed.up);
      barSurfaceLocalVisualY = visualY - barSurfaceOriginY;
    }

    // Geometry passed to the bar for shadow exclusion in bar-surface-local coords.
    // Visible rect extends past the body by cornerRadius on the cross axis.
    AttachedPanelGeometry attachedGeometry;
    attachedGeometry.cornerRadius = cornerRadius;
    attachedGeometry.bulgeRadius = cornerRadius;
    if (barIsVertical) {
      attachedGeometry.x = static_cast<float>(barSurfaceLocalVisualX);
      attachedGeometry.y = static_cast<float>(barSurfaceLocalVisualY) - cornerRadius;
      attachedGeometry.width = static_cast<float>(panelWidth);
      attachedGeometry.height = static_cast<float>(panelHeight) + cornerRadius * 2.0F;
    } else {
      attachedGeometry.x = static_cast<float>(barSurfaceLocalVisualX) - cornerRadius;
      attachedGeometry.y = static_cast<float>(barSurfaceLocalVisualY);
      attachedGeometry.width = static_cast<float>(panelWidth) + cornerRadius * 2.0F;
      attachedGeometry.height = static_cast<float>(panelHeight);
    }
    m_attachedPanelGeometry = attachedGeometry;
    m_contentFit.align = barIsBottom ? CardAlign::End : (barIsVertical ? CardAlign::Center : CardAlign::Start);
    m_contentFit.slotInsetY = m_panelInsetY;
    m_contentFit.slotHeight = panelHeight;
    m_contentFit.slotOutputY = visualY;
    m_contentFit.attachedSlotGeometry = attachedGeometry;

    // Anchor against the bar's reserved edge and honor other surfaces' exclusive
    // zones (exclusive_zone = 0). The compositor stacks the panel past any external
    // reservation on that edge exactly as it does the bar, so the panel tracks the
    // bar's real on-screen position. surfaceX/surfaceY are computed from the bar's
    // config edge; subtracting the bar's own reservation on the main axis avoids
    // double-counting it. With no other reservation this matches the old absolute
    // placement; it self-corrects by the external reservation when one exists.
    const std::int32_t barReserved =
        shell::chromeReservesEdge(barConfig.hide) ? reservedBarEdgeDistance(barConfig, shadowConfig) : 0;
    std::uint32_t attachedAnchor = LayerShellAnchor::Top | LayerShellAnchor::Left;
    std::int32_t attachedMarginTop = surfaceY;
    std::int32_t attachedMarginRight = 0;
    std::int32_t attachedMarginBottom = 0;
    std::int32_t attachedMarginLeft = surfaceX;
    if (barIsBottom) {
      attachedAnchor = LayerShellAnchor::Bottom | LayerShellAnchor::Left;
      attachedMarginTop = 0;
      attachedMarginBottom = outputHeight - static_cast<std::int32_t>(surfaceHeight) - surfaceY - barReserved;
    } else if (barIsRight) {
      attachedAnchor = LayerShellAnchor::Top | LayerShellAnchor::Right;
      attachedMarginLeft = 0;
      attachedMarginRight = outputWidth - static_cast<std::int32_t>(surfaceWidth) - surfaceX - barReserved;
    } else if (barIsLeft) {
      attachedMarginLeft = surfaceX - barReserved;
    } else {
      attachedMarginTop = surfaceY - barReserved;
    }

    // Left-anchored margins are output coordinates, but the compositor shifts them past a left reservation: a panel in
    // the right half anchors right, so it keeps its inset from the right edge.
    if (!barIsVertical) {
      if (const auto margin = shell::panel_edge_placement::rightMargin(
              outputWidth, surfaceX, static_cast<std::int32_t>(surfaceWidth), visualX,
              static_cast<std::int32_t>(panelWidth)
          )) {
        attachedAnchor = (attachedAnchor & ~LayerShellAnchor::Left) | LayerShellAnchor::Right;
        attachedMarginLeft = 0;
        attachedMarginRight = *margin;
      }
    }

    auto attachedConfig = LayerSurfaceConfig{
        .nameSpace = "andromeda-attached-panel",
        .layer = panelLayer,
        .anchor = attachedAnchor,
        .width = surfaceWidth,
        .height = surfaceHeight,
        .exclusiveZone = 0,
        .marginTop = attachedMarginTop,
        .marginRight = attachedMarginRight,
        .marginBottom = attachedMarginBottom,
        .marginLeft = attachedMarginLeft,
        .keyboard = attachedKeyboardPlan.initial,
        .defaultWidth = surfaceWidth,
        .defaultHeight = surfaceHeight,
        .prewarmBlur = true,
        .opening = OpeningGlass{
            .role = sheetRole(),
            .rect = {m_panelInsetX, m_panelInsetY, static_cast<int>(panelWidth), static_cast<int>(panelHeight)},
        },
    };

    auto layerSurfaceUnique = std::make_unique<LayerSurface>(m_platform->wayland(), std::move(attachedConfig));
    m_layerSurface = layerSurfaceUnique.get();
    m_surface = std::move(layerSurfaceUnique);
    m_bodyGlass = BodyGlass::None;
    m_bodyGlassInput.reset();
    m_surface->setAccessibleTitle(panelAccessibleTitle(m_activePanelId));
    configureSurfaceCallbacks(*m_surface);
    logFirstFrame(*m_surface);
    if (wantsOutsideDismiss) {
      m_panelOutputInputRect = InputRect{visualX, visualY, static_cast<int>(panelWidth), static_cast<int>(panelHeight)};
      m_clickShield.setPanelInputRect(request.output, *m_panelOutputInputRect);
    }

    m_lifecycle.apply(panel_lifecycle::BeginInit{});
    const bool ok = m_layerSurface->initialize(request.output);
    endInitialization(ok);

    if (ok) {
      m_output = request.output;
      m_wlSurface = m_surface->wlSurface();
      if (m_dsk == nullptr) {
        m_dsk = m_surface->dsk();
        bindBackdrop();
      }
      m_surface->setInputRegion(
          {InputRect{m_panelInsetX, m_panelInsetY, static_cast<int>(panelWidth), static_cast<int>(panelHeight)}}
      );
      setBodyGlass(BodyGlass::None);
      publishAttachedPanelGeometry(m_attachedRevealProgress);
      m_surface->requestRedraw();
      if (hasFocusGrab && wantsOutsideDismiss) {
        activateFocusGrab();
      }
      if (attachedKeyboardPlan.relaxed.has_value()) {
        relaxKeyboardLater(*attachedKeyboardPlan.relaxed);
      }
      kLog.debug("panel manager: opened \"{}\" as attached layer-shell", panelId);
      if (m_panelOpenedCallback) {
        m_panelOpenedCallback();
      }
      return;
    }

    if (m_attachedPanelGeometryCallback) {
      m_attachedPanelGeometryCallback(request.output, m_sourceBarName, std::nullopt);
    }
    m_dsk = nullptr;
    m_surface.reset();
    m_layerSurface = nullptr;
    m_attachedToBar = false;
    m_panelInsetX = 0;
    m_panelInsetY = 0;
    m_panelVisualWidth = 0;
    m_panelVisualHeight = 0;
    m_attachedBackgroundOpacity = 1.0F;
    m_attachedRevealProgress = 1.0F;
    m_detachedRevealProgress = 1.0F;
    m_attachedRevealDirection = AttachedRevealDirection::Down;
    m_detachedRevealDirection = AttachedRevealDirection::Down;
    m_keyboardRelaxTimer.stop();
    m_attachedBarPosition.clear();
    m_attachedPanelGeometry.reset();
    m_contentFit.attachedSlotGeometry.reset();
    m_attachedOpenAnimationPending = false;
    kLog.warn("panel manager: attached layer-shell failed for \"{}\", falling back to standalone", panelId);
    if (m_attachedPanelStateCallback) {
      m_attachedPanelStateCallback(request.output, m_sourceBarName, false);
    }
    if (m_panelLayer != floatingPanelLayer) {
      m_clickShield.setLayer(floatingPanelLayer);
      m_panelLayer = floatingPanelLayer;
    }
  }

  auto layerSurface = std::make_unique<LayerSurface>(m_platform->wayland(), std::move(surfaceConfig));
  m_layerSurface = layerSurface.get();
  m_surface = std::move(layerSurface);
  m_bodyGlass = BodyGlass::None;
  m_bodyGlassInput.reset();
  m_surface->setAccessibleTitle(panelAccessibleTitle(m_activePanelId));
  m_panelInsetX = detachedShadowBleed.left;
  m_panelInsetY = detachedShadowBleed.up;
  m_panelSurfaceOrigin = {static_cast<float>(detachedPanelInputRect.x) - static_cast<float>(m_panelInsetX),
                          static_cast<float>(detachedPanelInputRect.y) - static_cast<float>(m_panelInsetY)};
  m_panelVisualWidth = panelWidth;
  m_panelVisualHeight = panelHeight;
  m_contentFit.align = detachedCardAlign;
  m_contentFit.slotInsetY = m_panelInsetY;
  m_contentFit.slotHeight = panelHeight;
  m_contentFit.slotOutputY = detachedPanelInputRect.y;
  m_contentFit.desiredTopY = islandTopY;
  m_detachedBleedRight = detachedShadowBleed.right;
  m_detachedBleedBottom = detachedShadowBleed.down;
  m_attachedBackgroundOpacity = 1.0F;
  m_attachedRevealProgress = 1.0F;
  // This path publishes the compositor blur region before the first scene build.
  // Keep detached panels hidden until buildScene applies the opening reveal.
  m_detachedRevealProgress = 0.0F;
  m_attachedRevealDirection = AttachedRevealDirection::Down;
  m_detachedRevealDirection = detachedDirection;
  m_attachedPanelGeometry.reset();
  m_attachedToBar = false;
  configureSurfaceCallbacks(*m_surface);
  logFirstFrame(*m_surface);
  if (wantsOutsideDismiss) {
    m_panelOutputInputRect = detachedPanelInputRect;
    m_clickShield.setPanelInputRect(request.output, *m_panelOutputInputRect);
  }

  // Guard against re-entrancy: initialize can process queued Wayland events.
  m_lifecycle.apply(panel_lifecycle::BeginInit{});
  bool ok = m_layerSurface->initialize(request.output);
  endInitialization(ok);

  if (!ok) {
    kLog.warn("panel manager: failed to initialize surface for panel \"{}\"", panelId);
    deactivateOutsideClickHandlers();
    m_keyboardRelaxTimer.stop();
    m_surface.reset();
    resetSheet();
    return;
  }

  m_output = request.output;
  m_wlSurface = m_surface->wlSurface();
  if (m_modeCard) {
    configureModeCardSlot(m_surface->width(), m_surface->height());
  } else {
    m_surface->setInputRegion(
        {InputRect{m_panelInsetX, m_panelInsetY, static_cast<int>(panelWidth), static_cast<int>(panelHeight)}}
    );
  }
  setBodyGlass(BodyGlass::None);
  // Activate outside-click dismissal (focus grab or click shield).
  if (hasFocusGrab && wantsOutsideDismiss) {
    activateFocusGrab();
  }
  if (keyboardPlan.relaxed.has_value()) {
    relaxKeyboardLater(*keyboardPlan.relaxed);
  }
  kLog.debug("panel manager: opened \"{}\"", panelId);
  if (m_panelOpenedCallback) {
    m_panelOpenedCallback();
  }
}

void PanelManager::activateClickShield(LayerShellLayer layer) {
  if (m_activePanel == nullptr || m_platform == nullptr) {
    return;
  }
  // Prefer the native focus-grab path. Skip the shield and let
  // activateFocusGrab handle it later.
  auto* grabService = m_platform->focusGrabService();
  if (grabService != nullptr && grabService->available()) {
    return;
  }
  std::vector<wl_output*> outputs;
  outputs.reserve(m_platform->outputs().size());
  for (const auto& wlOutput : m_platform->outputs()) {
    if (wlOutput.output != nullptr) {
      outputs.push_back(wlOutput.output);
    }
  }
  m_clickShield.activate(outputs, layer, m_clickShieldExcludeRectsProvider);
}

void PanelManager::activateFocusGrab() {
  if (m_platform == nullptr || m_wlSurface == nullptr) {
    return;
  }
  auto* grabService = m_platform->focusGrabService();
  if (grabService == nullptr || !grabService->available()) {
    return;
  }
  // Whitelist the panel, bars, and panel-owned popups. Clicks on whitelisted
  // surfaces pass through normally. Clicks anywhere else clear the grab and
  // close the panel.
  m_focusGrab = grabService->createGrab();
  if (m_focusGrab == nullptr) {
    return;
  }
  m_focusGrab->setOnCleared([this] {
    if (isOpen() && !m_lifecycle.closing()) {
      closePanel();
    }
  });
  grabService->setPopupGrabHost(this);

  // Start with the panel as the sole surface so the compositor cannot choose a
  // bar as the initial keyboard target.
  m_focusGrab->addSurface(m_wlSurface);
  m_focusGrab->commit();
  addFocusGrabWhitelistSurfaces(*m_focusGrab, m_wlSurface);
  m_focusGrab->commit();
}

void PanelManager::applyKeyboardRelaxation(LayerShellKeyboard mode) {
  if (m_layerSurface == nullptr) {
    return;
  }
  if (m_focusGrab == nullptr) {
    m_layerSurface->setKeyboardInteractivity(mode);
    return;
  }
  if (m_platform == nullptr || m_wlSurface == nullptr) {
    return;
  }

  auto* grabService = m_platform->focusGrabService();
  if (grabService == nullptr || !grabService->available()) {
    return;
  }

  auto replacement = grabService->createGrab();
  if (replacement == nullptr) {
    return;
  }
  replacement->setOnCleared([this] {
    if (isOpen() && !m_lifecycle.closing()) {
      closePanel();
    }
  });

  wl_surface* focusSurface = m_wlSurface;
  if (wl_surface* current = m_platform->lastKeyboardSurface(); isFocusGrabWhitelistSurface(current)) {
    focusSurface = current;
  }
  replacement->addSurface(focusSurface);

  // A fresh grab must start after the layer commit so its keyboard refocus wins
  // over compositors applying follow-mouse focus during Exclusive -> OnDemand.
  m_focusGrab.reset();
  m_layerSurface->setKeyboardInteractivity(mode);
  m_focusGrab = std::move(replacement);
  grabService->setPopupGrabHost(this);

  // Keep the first commit limited to the previous focus surface. The
  // compositor may choose any surface when a grab first becomes active.
  m_focusGrab->commit();

  addFocusGrabWhitelistSurfaces(*m_focusGrab, focusSurface);
  m_focusGrab->commit();
}

void PanelManager::addFocusGrabWhitelistSurfaces(FocusGrab& grab, wl_surface* excludedSurface) {
  const auto addSurface = [&grab, excludedSurface](wl_surface* surface) {
    if (surface != nullptr && surface != excludedSurface) {
      grab.addSurface(surface);
    }
  };

  addSurface(m_wlSurface);
  if (m_focusGrabBarSurfacesProvider) {
    auto bars = m_focusGrabBarSurfacesProvider();
    for (auto* surface : bars) {
      addSurface(surface);
    }
  }
  for (auto* surface : m_focusGrabPopupSurfaces) {
    addSurface(surface);
  }
}

bool PanelManager::isFocusGrabWhitelistSurface(wl_surface* surface) const {
  if (surface == nullptr) {
    return false;
  }
  if (surface == m_wlSurface || m_focusGrabPopupSurfaces.contains(surface)) {
    return true;
  }
  if (m_focusGrabBarSurfacesProvider == nullptr) {
    return false;
  }
  const auto bars = m_focusGrabBarSurfacesProvider();
  return std::ranges::find(bars, surface) != bars.end();
}

void PanelManager::deactivateOutsideClickHandlers() {
  m_clickShield.deactivate();
  if (m_platform != nullptr) {
    if (auto* svc = m_platform->focusGrabService(); svc != nullptr && svc->popupGrabHost() == this) {
      svc->setPopupGrabHost(nullptr);
    }
  }
  m_focusGrab.reset();
  m_focusGrabPopupSurfaces.clear();
}

bool PanelManager::mayRestoreInputRegion() const {
  return !m_outgoingDragInputSuspended && !m_retiring && !(m_activePanelId == "shelf" && m_lifecycle.closing());
}

void PanelManager::closePanel(bool animateClose) {
  if (m_lifecycle.initializing()) {
    m_lifecycle.apply(panel_lifecycle::Requested<PendingOpen>{panel_lifecycle::CloseRequest{animateClose}});
    return;
  }
  if (!isOpen() || !m_lifecycle.apply(panel_lifecycle::BeginClose{}).accepted) {
    return;
  }

  kLog.debug("panel manager: closing \"{}\"", m_activePanelId);
  if (m_activePanel != nullptr) {
    m_activePanel->onCloseStarted();
  }
  closeMenus();

  // Drop the outside-click handlers as soon as close starts.
  // During the close animation we want clicks on apps to behave normally.
  deactivateOutsideClickHandlers();

  // Disable input during close animation; the window below gets keyboard focus back now, not when the spring settles.
  m_inputDispatcher.setSceneRoot(nullptr);
  if (m_layerSurface != nullptr) {
    if (m_activePanelId == "shelf") {
      // The fading layer remains mapped. Commit an empty region now so the next real press hits
      // the Dock (or other surface below it), even when keyboard interactivity is already None.
      m_layerSurface->setClickThrough(true);
    }
    m_layerSurface->setKeyboardInteractivity(LayerShellKeyboard::None);
  }
  m_attachedOpenAnimationPending = false;

  if (animateClose && m_sceneRoot != nullptr && m_activePanel != nullptr && m_activePanel->wantsCloseAnimation()) {
    m_destroy.advance();
    const MotionService& motion = MotionService::instance();
    const bool moves = motion.enabled() && !motion.reduced();
    // One Return (rulebook 7.4): the shape goes back on spring.close, the content leaves it on fade_out from the same
    // frame. Glass that reaches its source stays to the end; pieces and a scaled sheet fade with their content, so no
    // empty box shows.
    if (moves && m_attachedToBar && m_attachedRevealClipNode != nullptr) {
      startAttachedClose();
      fadeContent(false);
    } else if (moves && (startPiecesClose() || startDetachedMorphClose())) {
      fadeContent(false);
    } else if (!moves || !startDetachedScaleClose()) {
      m_closeMotion = CloseMotion::Fade;
      fadeSheet(false, closeEnd());
    }
    m_surface->requestRedraw();
  } else {
    destroyPanel();
  }
}

std::function<void()> PanelManager::closeEnd() {
  return [this, id = m_sheetId, gen = m_destroy.ticket()] {
    DeferredCall::callLaterIfAlive(m_alive, [this, id, gen] { endClose(id, gen); });
  };
}

void PanelManager::endClose(std::uint32_t sheetId, LatestRequest::Ticket gen) {
  if (sheetId == m_sheetId) {
    if (m_destroy.current(gen)) {
      destroyPanel();
    }
  } else if (m_parked != nullptr && m_parked->m_sheetId == sheetId && m_parked->m_destroy.current(gen)) {
    endRetiring();
  }
}

void PanelManager::exchangeSheets() { std::swap(static_cast<PanelSheet&>(*this), *m_parked); }

void PanelManager::resetSheet() {
  const std::shared_ptr<AnimationManager> animations = m_animations;
  static_cast<PanelSheet&>(*this) = PanelSheet{};
  m_animations = animations;
  m_sheetId = ++m_lastSheetId;
}

bool PanelManager::closeForSuccessor() {
  closeMenus();
  // A dialog or menu on this sheet would stay on screen, with input, above a panel that is leaving.
  if (m_attachedPopupCount != 0 || m_dialogCount != 0) {
    destroyPanelNow();
    return false;
  }
  if (m_lifecycle.phase() == panel_lifecycle::Phase::Open) {
    closePanel();
  }
  return m_lifecycle.closing();
}

void PanelManager::retirePanel() {
  if (!closeForSuccessor()) {
    return;
  }
  endRetiring();
  if (!m_lifecycle.apply(panel_lifecycle::Retire{}).accepted) {
    return;
  }
  dropInput();
  m_parked = std::make_unique<PanelSheet>();
  m_parked->m_animations = m_animations == m_animationPool[0] ? m_animationPool[1] : m_animationPool[0];
  m_parked->m_sheetId = ++m_lastSheetId;
  exchangeSheets();
  if (m_panelClosedCallback) {
    m_panelClosedCallback();
  }
}

// The sheet in hand becomes the retiring one: only its drawing goes on.
void PanelManager::dropInput() {
  m_retiring = true;
  m_keyboardRelaxTimer.stop();
  m_inputDispatcher.pointerLeave();
  m_pointerInside = false;
  TooltipManager::instance().restoreBarTooltipsForPanel(m_activePanelId);
  TooltipManager::instance().forceDestroy();
  if (m_layerSurface != nullptr) {
    m_layerSurface->setClickThrough(true);
  }
  if (m_platform != nullptr) {
    m_platform->stopKeyRepeat();
  }
}

void PanelManager::endRetiring() {
  const std::unique_ptr<PanelSheet> sheet = std::move(m_parked);
  if (sheet == nullptr) {
    return;
  }
  m_lifecycle.apply(panel_lifecycle::RetiredGone{});
  tearDown(*sheet);
}

void PanelManager::endClosingPanels() {
  endRetiring();
  if (m_lifecycle.closing()) {
    destroyPanelNow();
  }
}

bool PanelManager::reopenReturning(std::string_view panelId, const PanelOpenRequest& request) {
  const auto turnsBack = [&](const PanelSheet& sheet) {
    // A drag places its sheet under the finger, from the island on; another bar opens it at its own place.
    return request.tracker.expired() && request.output == sheet.m_output
        && (request.sourceBarName.empty() || request.sourceBarName == sheet.m_sourceBarName);
  };
  if (m_lifecycle.closing() && m_activePanelId == panelId) {
    if (!turnsBack(*this) || !m_lifecycle.apply(panel_lifecycle::Reopen{}).accepted) {
      return false;
    }
  } else if (m_parked != nullptr && m_parked->m_activePanelId == panelId) {
    if (!turnsBack(*m_parked)) {
      endRetiring();
      return false;
    }
    const bool leaves = closeForSuccessor();
    if (!m_lifecycle.apply(panel_lifecycle::Recall{}).accepted) {
      return false;
    }
    if (leaves) {
      dropInput();
    }
    exchangeSheets();
    m_retiring = false;
    if (!leaves) {
      m_parked.reset();
    } else if (m_panelClosedCallback) {
      m_panelClosedCallback();
    }
  } else {
    return false;
  }

  kLog.debug("panel manager: reopening \"{}\" during its close", panelId);
  // The close that still runs must not end the panel.
  m_destroy.advance();
  takeInput();
  turnCloseAround();
  if (!m_activePanel->isContextActive(request.context)) {
    m_activePanel->onOpen(request.context);
  }
  refresh();
  requestFrameTick();
  if (m_panelOpenedCallback) {
    m_panelOpenedCallback();
  }
  return true;
}

// The input half of an open, for a sheet that is on screen already.
void PanelManager::takeInput() {
  m_outgoingDragInputSuspended = false;
  m_layerSurface->setClickThrough(false);
  m_layerSurface->setInputRegion({InputRect{
      m_panelInsetX, m_panelInsetY, static_cast<int>(m_panelVisualWidth), static_cast<int>(m_panelVisualHeight)
  }});
  bindInputDispatcher();
  if (auto* area = m_activePanel->initialFocusArea(); area != nullptr) {
    m_inputDispatcher.setFocus(area);
  }

  const bool grab =
      m_platform != nullptr && m_platform->focusGrabService() != nullptr && m_platform->focusGrabService()->available();
  const bool dismiss =
      m_activePanel->dismissOnOutsideClick() && m_activePanel->keyboardMode() != LayerShellKeyboard::None;
  if (dismiss) {
    activateClickShield(m_panelLayer);
    if (m_panelOutputInputRect.has_value()) {
      m_clickShield.setPanelInputRect(m_output, *m_panelOutputInputRect);
    }
    activateFocusGrab();
  }
  const PanelKeyboardPlan plan =
      resolvePanelKeyboardPlan(m_activePanel->keyboardMode(), grab, grab && dismiss, m_attachedToBar);
  const LayerShellKeyboard rest = plan.relaxed.value_or(plan.initial);
  if (rest == LayerShellKeyboard::None) {
    return;
  }
  // A mapped layer takes the keyboard back only as an exclusive one.
  m_layerSurface->setKeyboardInteractivity(LayerShellKeyboard::Exclusive);
  if (rest != LayerShellKeyboard::Exclusive) {
    relaxKeyboardLater(rest);
  }
}

void PanelManager::bindInputDispatcher() {
  m_inputDispatcher.setSceneRoot(m_sceneRoot.get());
  m_inputDispatcher.setTextInputContext(m_surface.get(), m_platform->wayland().textInputService());
  m_inputDispatcher.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_platform->setCursorShape(serial, std::to_underlying(shape));
  });
  m_inputDispatcher.setHoverChangeCallback([this](InputArea* /*old*/, InputArea* next) {
    if (m_layerSurface != nullptr) {
      TooltipManager::instance().onHoverChange(next, m_surface.get(), m_platform->wayland().outputId(m_output));
    }
  });
  m_inputDispatcher.setFocusChangeCallback([this](InputArea* /*old*/, InputArea* next) {
    if (m_activePanel != nullptr && next != nullptr) {
      m_activePanel->scrollFocusedInputIntoView(next);
    }
  });
}

void PanelManager::relaxKeyboardLater(LayerShellKeyboard mode) {
  m_keyboardRelaxTimer.start(kKeyboardRelaxDelay, [this, id = m_sheetId, mode] {
    if (id == m_sheetId && m_layerSurface != nullptr && !m_lifecycle.closing()) {
      applyKeyboardRelaxation(mode);
    }
  });
}

// Every motion here is the open's own, retargeted: it goes on from the shape and velocity the close left on screen.
void PanelManager::turnCloseAround() {
  using Property = DskSurfaceClient::Property;
  m_animations->cancel(std::exchange(m_closeEnd, 0));
  if (m_closeMotion == CloseMotion::Morph && std::exchange(m_cardClipRunning, false)) {
    (void)setCardHeight(m_contentFit.targetHeight);
  }
  switch (m_closeMotion) {
  case CloseMotion::Attached:
    // Closed before the bar settled: the open has not begun yet.
    if (attachedRevealOnCompositor() && m_attachedRevealProgress < 1.0F) {
      m_attachedOpenAnimationPending = true;
      startAttachedOpenAnimation();
    } else {
      slideAttached(true);
    }
    break;
  case CloseMotion::Pieces:
    pourPieces(true);
    break;
  case CloseMotion::Morph:
    m_morphSettled = false;
    m_morphExtend = true;
    placePanelChrome();
    applyDetachedReveal(m_detachedRevealProgress);
    m_dsk->animate(Property::Opacity, DskSurfaceClient::Curve::SpringEffectsFast, {1.0, 0.0, 0.0, 0.0});
    m_dsk->animate(Property::Radius, openCurve(), {panelRadius(), 0.0, 0.0, 0.0});
    animateMorphClip(openCurve());
    m_morphClipRunning = true;
    driveContentMorph(1.0F, true);
    break;
  case CloseMotion::Scale:
    m_dsk->animate(Property::Opacity, DskSurfaceClient::Curve::SpringEffects, {1.0, 0.0, 0.0, 0.0});
    m_dsk->animate(Property::Translate, openCurve(), {0.0, 0.0, 0.0, 0.0});
    m_dsk->animate(Property::Scale, openCurve(), {1.0, 0.0, 0.0, 0.0});
    break;
  case CloseMotion::Fade:
    fadeSheet(true);
    if (m_attachedToBar && m_attachedRevealProgress < 1.0F) {
      m_attachedOpenAnimationPending = true;
      startAttachedOpenAnimation();
    }
    break;
  }
  if (m_closeMotion != CloseMotion::Fade && m_closeMotion != CloseMotion::Scale && !m_contentWaits) {
    fadeContent(true);
  }
  if (m_cardClipRunning) {
    (void)morphCardHeight(m_contentFit.targetHeight);
  }
  if (m_hop.has_value() && m_hop->landed) {
    finishSheetHop();
  }
}

void PanelManager::endInitialization(bool ok) {
  auto ended = m_lifecycle.apply(panel_lifecycle::InitEnded{ok});
  if (auto* open = std::get_if<PendingOpen>(&ended.replay)) {
    DeferredCall::callLaterIfAlive(m_alive, [this, open = std::move(*open)]() mutable {
      open.request.context = open.context;
      open.request.sourceBarName = open.sourceBarName;
      openPanel(open.panelId, open.request);
    });
  } else if (const auto* close = std::get_if<panel_lifecycle::CloseRequest>(&ended.replay)) {
    DeferredCall::callLaterIfAlive(m_alive, [this, animate = close->animate] { closePanel(animate); });
  }
}

void PanelManager::prewarmPanels(std::vector<std::string> panelIds) {
  m_prewarmQueue = std::move(panelIds);
  std::ranges::reverse(m_prewarmQueue);
  prewarmNext();
}

void PanelManager::prewarmNext() {
  if (m_prewarmQueue.empty() || m_renderContext == nullptr) {
    m_prewarmQueue.clear();
    return;
  }
  // A real open warms its own panel; the rest wait until it closes.
  if (m_activePanel != nullptr || m_parked != nullptr || m_lifecycle.initializing()) {
    m_prewarmTimer.start(std::chrono::seconds(1), [this] { prewarmNext(); });
    return;
  }
  const std::string id = std::move(m_prewarmQueue.back());
  m_prewarmQueue.pop_back();
  if (Panel* const built = getOrBuildPanel(id); built != nullptr) {
    Panel& panel = *built;
    float scale = 1.0F;
    if (m_platform != nullptr) {
      if (const auto* output = m_platform->wayland().findOutputByWl(m_platform->preferredInteractiveOutput());
          output != nullptr) {
        scale = std::max(1.0F, static_cast<float>(output->configuredScaleNumerator) / 120.0F);
      }
    }
    noctalia::profiling::ScopedTimer t(kLog, "panel: prewarm " + id);
    panel.setContentScale(shell::panel_surface::contentScale(m_config));
    panel.setAnimationManager(m_animations.get());
    panel.create();
    const std::unique_ptr<Node> root = panel.releaseRoot();
    ScaledRenderer renderer(*m_renderContext, scale);
    panel.update(renderer);
    panel.layout(renderer, panel.preferredWidth(), panel.preferredHeight());
    panel.onClose();
    m_animations->cancelAll();
  }
  if (m_prewarmQueue.empty()) {
    kLog.info("panel prewarm done");
    return;
  }
  m_prewarmTimer.start(std::chrono::milliseconds(0), [this] { prewarmNext(); });
}

void PanelManager::destroyPanelNow() {
  // Bump the generation first so any in-flight deferred destroyPanel is a no-op.
  m_destroy.advance();
  destroyPanel();
}

void PanelManager::onOutputRemoved(wl_output* output) {
  if (output != nullptr && m_parked != nullptr && output == m_parked->m_output) {
    endRetiring();
  }
  if (output != nullptr && output == m_output) {
    destroyPanelNow();
  }
  m_persistentHost.onOutputRemoved(output);
}

bool PanelManager::sameBar(const PanelSheet& a, const PanelSheet& b) {
  return a.m_attachedToBar && b.m_attachedToBar && a.m_output == b.m_output && a.m_sourceBarName == b.m_sourceBarName;
}

void PanelManager::tearDown(PanelSheet& sheet) {
  if (sheet.m_attachedToBar && sheet.m_output != nullptr && (&sheet == this || !sameBar(sheet, *this))) {
    if (m_attachedPanelGeometryCallback) {
      m_attachedPanelGeometryCallback(sheet.m_output, sheet.m_sourceBarName, std::nullopt);
    }
    if (m_attachedPanelStateCallback) {
      m_attachedPanelStateCallback(sheet.m_output, sheet.m_sourceBarName, false);
    }
  }
  sheet.m_animations->cancelAll();
  if (sheet.m_activePanel != nullptr) {
    sheet.m_activePanel->onClose();
  }
  sheet.m_hop.reset();
  sheet.m_selectPopup.reset();
  sheet.m_panelMenu.reset();
  sheet.m_sceneRoot.reset();
  sheet.m_pieceShapes.clear();
  sheet.m_dsk = nullptr;
  sheet.m_surface.reset();
}

void PanelManager::destroyPanel() {
  if (!m_lifecycle.apply(panel_lifecycle::Destroyed{}).accepted) {
    return;
  }
  // Defensive: closePanel deactivates first, but destroyPanel can also be
  // reached directly when openPanel preempts an open panel.
  deactivateOutsideClickHandlers();
  m_pointerInside = false;
  m_attachedPopupCount = 0;
  m_inputDispatcher.setSceneRoot(nullptr);
  // Hover leave only fades tooltips asynchronously. Destroy them (and any
  // open context menu) before the layer surface — xdg_popup must die first.
  TooltipManager::instance().restoreBarTooltipsForPanel(m_activePanelId);
  TooltipManager::instance().forceDestroy();
  closeMenus();
  m_dialogCount = 0;
  tearDown(*this);
  resetSheet();
  m_keyboardRelaxTimer.stop();
  if (m_platform != nullptr) {
    m_platform->stopKeyRepeat();
  }
  if (m_panelClosedCallback) {
    m_panelClosedCallback();
  }
}

void PanelManager::togglePanel(const std::string& panelId, PanelOpenRequest request) {
  if (const auto moved = movedPagePanel(panelId, request.context)) {
    request.context = {};
    togglePanel(*moved, request);
    return;
  }
  if (const auto alias = m_panelAliases.find(panelId); alias != m_panelAliases.end()) {
    request.context = alias->second.second;
    togglePanel(alias->second.first, request);
    return;
  }
  if (const auto window = m_windowPanels.find(panelId); window != m_windowPanels.end()) {
    openWindowPanel(window->second, true, request);
    return;
  }
  if (m_persistentHost.hasPanel(panelId)) {
    if (m_persistentHost.isOpen(panelId)) {
      m_persistentHost.close(panelId);
      return;
    }
    openPanel(panelId, request);
    return;
  }
  // A closing panel takes the open path: pressed while it animates out, it turns around (reopenReturning).
  if (isOpen() && !m_lifecycle.closing() && m_activePanelId == panelId
      && !targetsAnotherOutput(panelId, request.output)) {
    if (!request.context.empty() && m_activePanel != nullptr) {
      if (m_activePanel->isContextActive(request.context)) {
        closePanel();
        return;
      }
      // The open sheet keeps its place and morphs to the new page; a reopen would restart the open morph from zero.
      m_activePanel->onOpen(request.context);
      refresh();
      return;
    }
    closePanel();
  } else {
    openPanel(panelId, request);
  }
}

void PanelManager::togglePanel(const std::string& panelId) {
  if (const auto alias = m_panelAliases.find(panelId); alias != m_panelAliases.end()) {
    togglePanel(alias->second.first, PanelOpenRequest{.context = alias->second.second});
    return;
  }
  if (const auto window = m_windowPanels.find(panelId); window != m_windowPanels.end()) {
    openWindowPanel(window->second, true, {});
    return;
  }
  if (m_persistentHost.hasPanel(panelId)) {
    if (m_persistentHost.isOpen(panelId)) {
      m_persistentHost.close(panelId);
      return;
    }
    openPanel(panelId, PanelOpenRequest{});
    return;
  }
  if (isOpen() && !m_lifecycle.closing() && m_activePanelId == panelId) {
    closePanel();
    return;
  }
  // Output left unset: openPanel resolves it (focus source, else compositor probe).
  openPanel(panelId, PanelOpenRequest{});
}

bool PanelManager::onPointerEvent(const PointerEvent& event) {
  const bool ignorePointer = (m_activePanel != nullptr && m_activePanel->ignorePointerEvent());

  // A context menu may belong to a persistent plugin panel, for which the
  // ordinary single-panel host is closed. Route the grabbing popup first.
  if (m_activePopup != nullptr) {
    const bool onPopup = (event.surface != nullptr && event.surface == m_activePopup->surface());
    if (ignorePointer && onPopup) {
      return true;
    }
    if (m_activePopup->onPointerEvent(event)) {
      return true;
    }
    if (event.type == PointerEvent::Type::Button && event.pressed) {
      m_activePopup->close();
      return true;
    }
  }

  // Persistent panels own separate surfaces; the host claims only its own.
  if (m_persistentHost.onPointerEvent(event)) {
    return true;
  }
  if (!isOpen() || m_lifecycle.initializing()) {
    return false;
  }

  if (m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen()) {
    const bool onSelect = (event.surface != nullptr && event.surface == m_selectPopup->surface());
    if (ignorePointer && onSelect) {
      return true;
    }
    if (m_selectPopup->onPointerEvent(event)) {
      return true;
    }
    if (event.type == PointerEvent::Type::Button && event.pressed) {
      m_selectPopup->closeSelectDropdown();
      return true;
    }
  }

  if (m_attachedPopupCount > 0) {
    if (WaylandSurface::wlOf(event.surface) == m_wlSurface) {
      if (event.type == PointerEvent::Type::Enter) {
        m_pointerInside = true;
      } else if (event.type == PointerEvent::Type::Leave) {
        m_pointerInside = false;
      }
    }
    return false;
  }

  if (m_activePanel != nullptr && m_surface != nullptr && WaylandSurface::wlOf(event.surface) == m_wlSurface && !ignorePointer
      && m_activePanel->interceptPointerEvent(
          event, static_cast<float>(m_surface->width()), static_cast<float>(m_surface->height())
      )) {
    m_inputDispatcher.cancelPointerCapture();
    return true;
  }

  switch (event.type) {
  case PointerEvent::Type::Enter: {
    if (WaylandSurface::wlOf(event.surface) == m_wlSurface) {
      m_pointerInside = true;
      if (!ignorePointer) {
        m_inputDispatcher.pointerEnter(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
      }
    }
    break;
  }
  case PointerEvent::Type::Leave: {
    if (WaylandSurface::wlOf(event.surface) == m_wlSurface) {
      m_pointerInside = false;
      if (!ignorePointer) {
        m_inputDispatcher.pointerLeave();
      }
    }
    break;
  }
  case PointerEvent::Type::Motion: {
    if (!m_pointerInside || ignorePointer) {
      return false;
    }
    m_inputDispatcher.pointerMotion(static_cast<float>(event.sx), static_cast<float>(event.sy), 0);
    break;
  }
  case PointerEvent::Type::Button: {
    bool pressed = event.pressed;

    // Click outside panel closes it.
    if (pressed && !m_pointerInside) {
      closePanel();
      return false;
    }

    if (m_pointerInside) {
      if (ignorePointer) {
        return true;
      }
      if (pressed
          && WaylandSurface::wlOf(event.surface) == m_wlSurface
          && m_inputDispatcher.hoveredArea() == nullptr
          && m_activePanel != nullptr
          && m_activePanel->dismissTransientUi()) {
        refresh();
        return true;
      }

      m_inputDispatcher.pointerButton(
          static_cast<float>(event.sx), static_cast<float>(event.sy), event.button, pressed, event.serial, event.time,
          event.touch
      );
    }
    break;
  }
  case PointerEvent::Type::Axis: {
    if (!m_pointerInside || ignorePointer) {
      return false;
    }
    m_inputDispatcher.pointerAxis(
        static_cast<float>(event.sx), static_cast<float>(event.sy), event.axis, event.axisSource, event.axisValue,
        event.axisDiscrete, event.axisValue120, event.axisLines
    );
    break;
  }
  }

  if (m_updateOnRelease && !m_inputDispatcher.pointerCaptured()) {
    m_updateOnRelease = false;
    requestUpdateOnly();
  }

  // Pointer interactions often only affect visual state.
  // Relayout only when the scene explicitly accumulated layout invalidation.
  if (m_surface != nullptr && m_sceneRoot != nullptr && (m_sceneRoot->paintDirty() || m_sceneRoot->layoutDirty())) {
    if (m_sceneRoot->layoutDirty() && m_activePanel != nullptr && !m_activePanel->deferPointerRelayout()) {
      m_surface->requestLayout();
    } else {
      m_surface->requestRedraw();
    }
  }

  return m_pointerInside;
}

bool PanelManager::isOpen() const noexcept { return m_lifecycle.phase() != panel_lifecycle::Phase::Closed; }

bool PanelManager::isClosing() const noexcept { return m_lifecycle.closing(); }

bool PanelManager::isOpenPanel(std::string_view panelId) const noexcept {
  if (m_persistentHost.hasPanel(panelId)) {
    return m_persistentHost.isOpen(panelId);
  }
  return isOpen() && m_activePanelId == panelId;
}

bool PanelManager::targetsAnotherOutput(std::string_view panelId, wl_output* triggerOutput) const {
  return triggerOutput != nullptr && triggerOutput != m_output && isOpen() && m_activePanelId == panelId
      && m_activePanel != nullptr && m_activePanel->outputPolicy() != Panel::OutputPolicy::Shared;
}

bool PanelManager::isPanelTransitionActive() const noexcept {
  if (!isOpen()) {
    return false;
  }
  if (m_lifecycle.closing() || m_attachedOpenAnimationPending) {
    return true;
  }
  if (m_attachedToBar) {
    return m_attachedRevealProgress < 0.999F;
  }
  return m_detachedRevealProgress < 0.999F;
}

bool PanelManager::isAttachedOpen() const noexcept { return isOpen() && m_attachedToBar; }

wl_output* PanelManager::attachedPanelOutput() const noexcept { return m_output; }

std::string_view PanelManager::attachedSourceBarName() const noexcept { return m_sourceBarName; }

const std::string& PanelManager::activePanelId() const noexcept { return m_activePanelId; }

bool PanelManager::isActivePanelContext(std::string_view context) const noexcept {
  if (!isOpen() || m_activePanel == nullptr) {
    return false;
  }
  return m_activePanel->isContextActive(context);
}

void PanelManager::refresh() {
  m_persistentHost.refresh();
  if (!isOpen() || m_renderContext == nullptr || m_activePanel == nullptr || m_surface == nullptr) {
    return;
  }
  if (m_activePanel->deferExternalRefresh()) {
    return;
  }

  m_surface->requestUpdate();
}

void PanelManager::refreshPanel(std::string_view panelId) {
  if (m_persistentHost.hasPanel(panelId)) {
    m_persistentHost.refreshPanel(panelId);
    return;
  }
  if (isOpenPanel(panelId)) {
    refresh();
  }
}

void PanelManager::closePanelById(std::string_view panelId) {
  if (m_persistentHost.hasPanel(panelId)) {
    m_persistentHost.close(std::string(panelId));
    return;
  }
  if (isOpenPanel(panelId)) {
    closePanel();
  }
}

void PanelManager::requestAnimationFrameForPanel(std::string_view panelId) {
  if (m_persistentHost.hasPanel(panelId)) {
    m_persistentHost.requestAnimationFrame(panelId);
    return;
  }
  if (isOpenPanel(panelId)) {
    requestRedraw();
  }
}

void PanelManager::onIconThemeChanged() {
  m_persistentHost.onIconThemeChanged();
  if (!isOpen() || m_activePanel == nullptr || m_surface == nullptr) {
    return;
  }

  m_activePanel->onIconThemeChanged();
  m_surface->requestUpdate();
}

void PanelManager::focusArea(InputArea* area) {
  if (!isOpen() || m_sceneRoot == nullptr) {
    return;
  }
  m_inputDispatcher.setFocus(area);
}

void PanelManager::requestUpdateOnly() {
  if (!isOpen() || m_surface == nullptr) {
    return;
  }
  m_surface->requestUpdateOnly();
}

void PanelManager::requestLayout() {
  if (!isOpen() || m_surface == nullptr) {
    return;
  }
  m_surface->requestLayout();
}

void PanelManager::requestRedraw() {
  if (!isOpen() || m_surface == nullptr) {
    return;
  }
  m_surface->requestRedraw();
}

void PanelManager::requestFrameTick() {
  if (!isOpen() || m_surface == nullptr) {
    return;
  }
  m_surface->requestFrameTick();
}

void PanelManager::close() { closePanel(); }

void PanelManager::configureContextMenuPopup(ContextMenuPopup& popup) const {
  if (m_config != nullptr) {
    popup.setShadowConfig(m_config->config().shell.shadow);
  }
}

void PanelManager::setActivePopup(ContextMenuPopup* popup) {
  if (m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen()) {
    m_selectPopup->closeSelectDropdown();
  }
  if (m_activePopup != nullptr && m_activePopup != popup) {
    m_activePopup->close();
  }
  m_activePopup = popup;
}

void PanelManager::clearActivePopup() { m_activePopup = nullptr; }

// A menu leaves with its panel, not after it.
void PanelManager::closeMenus() {
  if (m_activePopup != nullptr) {
    m_activePopup->close();
    m_activePopup = nullptr;
  }
  if (m_selectPopup != nullptr) {
    m_selectPopup->closeSelectDropdown();
  }
}

void PanelManager::registerPopupSurface(wl_surface* surface) {
  if (surface == nullptr) {
    return;
  }
  const bool inserted = m_focusGrabPopupSurfaces.insert(surface).second;
  if (!inserted || m_focusGrab == nullptr) {
    return;
  }
  m_focusGrab->addSurface(surface);
  m_focusGrab->commit();
}

void PanelManager::unregisterPopupSurface(wl_surface* surface) {
  if (surface == nullptr) {
    return;
  }
  const bool removed = m_focusGrabPopupSurfaces.erase(surface) != 0;
  if (!removed || m_focusGrab == nullptr) {
    return;
  }
  m_focusGrab->removeSurface(surface);
  m_focusGrab->commit();
}

void PanelManager::beginAttachedPopup(Surface* surface) {
  if (surface == nullptr || WaylandSurface::wlOf(surface) != m_wlSurface) {
    return;
  }
  ++m_attachedPopupCount;
}

void PanelManager::setDialogDim(Surface* surface, bool dimmed) {
  if (surface == nullptr || WaylandSurface::wlOf(surface) != m_wlSurface || m_sceneRoot == nullptr) {
    return;
  }
  m_dialogCount = dimmed ? m_dialogCount + 1 : (m_dialogCount > 0 ? m_dialogCount - 1 : 0);
  if (m_dialogDim == nullptr) {
    m_dialogDim = static_cast<Box*>(m_sceneRoot->addChild(ui::box({})));
  }
  const Node* panel = m_bgNode != nullptr ? m_bgNode : m_sceneRoot.get();
  m_dialogDim->setPosition(panel->x(), panel->y());
  m_dialogDim->setSize(panel->width(), panel->height());
  m_dialogDim->setRadius(panelRadius());
  m_dialogDim->setFill(colorSpecFromRole(ColorRole::Shadow, isResolvedLightTheme() ? 0.20F : 0.40F));
  m_dialogDim->setVisible(m_dialogCount > 0);
  requestRedraw();
}

void PanelManager::endAttachedPopup(Surface* surface) {
  if (surface == nullptr || WaylandSurface::wlOf(surface) != m_wlSurface) {
    return;
  }
  if (m_attachedPopupCount > 0) {
    --m_attachedPopupCount;
  }
  if (m_attachedPopupCount > 0) {
    return;
  }
  m_pointerInside =
      m_platform != nullptr && m_platform->hasPointerPosition() && m_platform->lastPointerSurface() == m_wlSurface;
  const bool ignorePointer = (m_activePanel != nullptr && m_activePanel->ignorePointerEvent());
  if (m_pointerInside) {
    if (!ignorePointer) {
      m_inputDispatcher.pointerEnter(
          static_cast<float>(m_platform->lastPointerX()), static_cast<float>(m_platform->lastPointerY()),
          m_platform->lastInputSerial()
      );
    }
  } else {
    if (!ignorePointer) {
      m_inputDispatcher.pointerLeave();
    }
  }
  requestRedraw();
}

std::optional<LayerPopupParentContext> PanelManager::popupParentContextForSurface(Surface* surface) const noexcept {
  if (surface == nullptr || WaylandSurface::wlOf(surface) != m_wlSurface) {
    return std::nullopt;
  }
  return fallbackPopupParentContext();
}

std::optional<LayerPopupParentContext> PanelManager::fallbackPopupParentContext() const noexcept {
  if (!isOpen() || m_surface == nullptr || m_wlSurface == nullptr || m_layerSurface == nullptr) {
    return std::nullopt;
  }

  LayerPopupParentContext context;
  context.surface = m_surface.get();
  context.output = m_platform->wayland().outputId(m_output);
  context.width = m_surface->width();
  context.height = m_surface->height();
  if (m_layerSurface->layerSurface() == nullptr || context.width == 0 || context.height == 0) {
    return std::nullopt;
  }
  if (const auto* output = m_platform->findOutputByWl(m_output); output != nullptr && m_config != nullptr) {
    const shell::ChromeEdges chrome = shell::chromeEdges(m_config->config(), *output);
    const std::int32_t gap = static_cast<std::int32_t>(Style::spaceSm) * 2;
    context.roomWidth =
        static_cast<std::uint32_t>(std::max(0, output->effectiveLogicalWidth() - chrome.left - chrome.right - gap));
    context.roomHeight =
        static_cast<std::uint32_t>(std::max(0, output->effectiveLogicalHeight() - chrome.top - chrome.bottom - gap));
  }
  return context;
}

std::optional<LayerPopupParentContext>
PanelManager::popupParentContextForPanel(std::string_view panelId) const noexcept {
  if (m_persistentHost.hasPanel(panelId)) {
    return m_persistentHost.popupParentContext(panelId);
  }
  if (panelId != m_activePanelId) {
    return std::nullopt;
  }
  return fallbackPopupParentContext();
}

void PanelManager::requestActivationToken(
    std::string_view panelId, std::function<void(const std::string& token)> done
) const {
  if (m_platform == nullptr) {
    done({});
    return;
  }
  wl_surface* surface = nullptr;
  if (const auto context = popupParentContextForPanel(panelId); context.has_value()) {
    surface = WaylandSurface::wlOf(context->surface);
  }
  m_platform->requestActivationTokenAsync(surface, {}, std::move(done));
}

void PanelManager::requestUserActivationToken(std::function<void(std::string token)> done) const {
  if (m_platform == nullptr) {
    done({});
    return;
  }
  wl_surface* surface = m_platform->wayland().lastInputSource() == InputSource::Keyboard
      ? m_platform->lastKeyboardSurface()
      : m_platform->lastPointerSurface();
  if (surface == nullptr) {
    surface = liveShellSurface();
  }
  m_platform->requestActivationTokenAsync(surface, {}, std::move(done));
}

wl_surface* PanelManager::liveShellSurface() const {
  if (m_wlSurface != nullptr) {
    return m_wlSurface;
  }
  if (m_focusGrabBarSurfacesProvider) {
    for (wl_surface* surface : m_focusGrabBarSurfacesProvider()) {
      if (surface != nullptr) {
        return surface;
      }
    }
  }
  return nullptr;
}

void PanelManager::openWindowFromInput(
    bool userInput, bool windowOpen, std::function<void(std::string token)> open
) const {
  if (userInput && windowOpen) {
    requestUserActivationToken(std::move(open));
    return;
  }
  open({});
}

void PanelManager::openWindowPanel(const WindowPanel& window, bool toggle, const PanelOpenRequest& request) const {
  if (!request.activationToken.empty()) {
    window.open(toggle, request.output, request.activationToken);
    return;
  }
  openWindowFromInput(
      request.userInput, window.isOpen && window.isOpen(),
      [open = window.open, toggle, output = request.output](std::string token) {
        open(toggle, output, std::move(token));
      }
  );
}

void PanelManager::requestActivationTokenForPress(
    std::string_view panelId, std::uint32_t pressSerial, std::function<void(std::string token)> done
) const {
  if (m_platform == nullptr || m_activePanelId != panelId || m_lifecycle.phase() != panel_lifecycle::Phase::Open
      || m_surface == nullptr || !m_surface->hasPresented()) {
    done({});
    return;
  }
  if (pressSerial == 0) {
    m_platform->wayland().requestActivationTokenAsync(m_wlSurface, {}, std::move(done));
    return;
  }
  m_platform->wayland().requestActivationTokenFromPress(m_wlSurface, pressSerial, std::move(done));
}

bool PanelManager::onKeyboardEvent(const KeyboardEvent& event) {
  if (m_persistentHost.onKeyboardEvent(event)) {
    return true;
  }
  if (!isOpen()) {
    return false;
  }
  // Gate on compositor focus: route keys only when the surface owning this panel
  // input is the one the compositor reports as keyboard-focused.
  if (m_platform != nullptr) {
    wl_surface* const kbSurface = m_platform->lastKeyboardSurface();
    const bool onPanel = (m_wlSurface != nullptr && kbSurface == m_wlSurface);
    const bool onSelectPopup =
        (m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen() && kbSurface == WaylandSurface::wlOf(m_selectPopup->surface()));
    if (!onPanel && !onSelectPopup) {
      return false;
    }
  }
  // An initializing panel drops its own keys but still owns them.
  if (m_lifecycle.initializing()) {
    return true;
  }

  if (m_selectPopup != nullptr && m_selectPopup->isSelectDropdownOpen()) {
    m_selectPopup->onKeyboardEvent(event);
    return true;
  }

  if (event.pressed && KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers)) {
    if (m_activePanel != nullptr
        && m_activePanel->handleGlobalKey(event.sym, event.modifiers, event.pressed, event.preedit)) {
      if (m_surface != nullptr && m_sceneRoot != nullptr && (m_sceneRoot->paintDirty() || m_sceneRoot->layoutDirty())) {
        if (m_sceneRoot->layoutDirty()) {
          m_surface->requestLayout();
        } else {
          m_surface->requestRedraw();
        }
      }
      return true;
    }
    if (m_activePanel != nullptr && m_activePanel->dismissTransientUi()) {
      if (m_surface != nullptr && m_sceneRoot != nullptr && (m_sceneRoot->paintDirty() || m_sceneRoot->layoutDirty())) {
        if (m_sceneRoot->layoutDirty()) {
          m_surface->requestLayout();
        } else {
          m_surface->requestRedraw();
        }
      }
      return true;
    }
    closePanel();
    return true;
  }

  // A focused text input owns plain printable keys; the panel's global key
  // handler must not claim them (Space is a Validate chord but must type a space).
  const InputArea* const focusedArea = m_inputDispatcher.focusedArea();
  const bool textInputFocused = focusedArea != nullptr && focusedArea->textInputClient() != nullptr;
  const bool reserveForTextInput =
      event.pressed && textInputFocused && isPlainPrintableKey(event.utf32, event.modifiers, event.preedit);

  if (!reserveForTextInput
      && m_activePanel != nullptr
      && m_activePanel->handleGlobalKey(event.sym, event.modifiers, event.pressed, event.preedit)) {
    if (m_surface != nullptr && m_sceneRoot != nullptr && (m_sceneRoot->paintDirty() || m_sceneRoot->layoutDirty())) {
      if (m_sceneRoot->layoutDirty()) {
        m_surface->requestLayout();
      } else {
        m_surface->requestRedraw();
      }
    }
    return true;
  }

  m_inputDispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
  if (m_surface != nullptr && m_sceneRoot != nullptr && (m_sceneRoot->paintDirty() || m_sceneRoot->layoutDirty())) {
    if (m_sceneRoot->layoutDirty()) {
      m_surface->requestLayout();
    } else {
      m_surface->requestRedraw();
    }
  }
  return true;
}

bool PanelManager::attachedRevealOnCompositor() const {
  return m_attachedToBar && m_dsk != nullptr && m_sceneRoot != nullptr && MotionService::instance().enabled();
}

double PanelManager::attachedRevealMaxTravel() const {
  // One px short of the surface: a zero-size clip means no clip.
  const bool horizontal = m_attachedRevealDirection == AttachedRevealDirection::Left
      || m_attachedRevealDirection == AttachedRevealDirection::Right;
  return std::max(0.0, static_cast<double>(horizontal ? m_sceneRoot->width() : m_sceneRoot->height()) - 1.0);
}

DskSurfaceClient::Value PanelManager::attachedRevealShift(double travel) const {
  switch (m_attachedRevealDirection) {
  case AttachedRevealDirection::Down:
    return {0.0, -travel, 0.0, 0.0};
  case AttachedRevealDirection::Up:
    return {0.0, travel, 0.0, 0.0};
  case AttachedRevealDirection::Right:
    return {-travel, 0.0, 0.0, 0.0};
  case AttachedRevealDirection::Left:
    return {travel, 0.0, 0.0, 0.0};
  }
  return {};
}

DskSurfaceClient::Value PanelManager::attachedRevealClip(double travel) const {
  // Surface-local, so it moves with the shift; offsetting it by the travel keeps it still on screen.
  const double w = m_sceneRoot->width();
  const double h = m_sceneRoot->height();
  switch (m_attachedRevealDirection) {
  case AttachedRevealDirection::Down:
    return {0.0, travel, w, h - travel};
  case AttachedRevealDirection::Up:
    return {0.0, 0.0, w, h - travel};
  case AttachedRevealDirection::Right:
    return {travel, 0.0, w - travel, h};
  case AttachedRevealDirection::Left:
    return {0.0, 0.0, w - travel, h};
  }
  return {};
}

void PanelManager::startAttachedClose() {
  m_closeMotion = CloseMotion::Attached;
  slideAttached(false);
}

void PanelManager::slideAttached(bool shown) {
  using Property = DskSurfaceClient::Property;
  using EndReason = DskSurfaceClient::EndReason;
  if (!attachedRevealOnCompositor()) {
    m_attachedRevealAnimId = m_animations->drive(
        m_attachedRevealAnimId, m_attachedRevealProgress, shown ? 1.0F : 0.0F,
        Style::spring(shown ? openSpringToken() : Tokens::springClose), onSheet([this](float v) { applyAttachedReveal(v); }),
        shown ? std::function<void()>{} : closeEnd(), m_attachedRevealClipNode, 0.0F,
        Threshold::px(attachedRevealTravelPx()), true
    );
    return;
  }
  m_animations->cancel(std::exchange(m_attachedRevealAnimId, 0));
  const double travel = shown ? 0.0 : attachedRevealMaxTravel();
  const DskSurfaceClient::Curve curve = shown ? openCurve() : DskSurfaceClient::Curve::SpringClose;
  // An open panel at rest has no clip.
  if (!std::exchange(m_slideRunning, true)) {
    m_dsk->set(Property::Radius, {0.0, 0.0, 0.0, 0.0});
    m_dsk->set(Property::Clip, attachedRevealClip(0.0));
  }
  m_dsk->animate(Property::Translate, curve, attachedRevealShift(travel));
  if (!shown) {
    m_dsk->animate(Property::Clip, curve, attachedRevealClip(travel), [end = closeEnd()](EndReason) { end(); });
    return;
  }
  m_dsk->animate(Property::Clip, curve, attachedRevealClip(travel), onSheet([this](EndReason reason) {
    if (reason == EndReason::Finished && m_dsk != nullptr && !closing()) {
      m_slideRunning = false;
      m_dsk->set(DskSurfaceClient::Property::Clip, {0.0, 0.0, 0.0, 0.0});
    }
  }));
}

float PanelManager::attachedRevealTravelPx() const {
  return static_cast<float>(std::max(m_panelVisualWidth, m_panelVisualHeight));
}

void PanelManager::applyAttachedReveal(float progress) {
  m_attachedRevealProgress = std::clamp(progress, 0.0F, 1.0F);
  if (!m_attachedToBar || m_attachedRevealClipNode == nullptr || m_sceneRoot == nullptr) {
    if (m_attachedToBar && m_surface != nullptr) {
      setBodyGlass(BodyGlass::None);
    }
    return;
  }

  const float w = m_sceneRoot->width();
  const float h = m_sceneRoot->height();
  const float panelW = m_panelVisualWidth > 0 ? static_cast<float>(m_panelVisualWidth) : w;
  const float panelH = m_panelVisualHeight > 0 ? static_cast<float>(m_panelVisualHeight) : h;
  const float travelX = (m_attachedRevealDirection == AttachedRevealDirection::Left
                         || m_attachedRevealDirection == AttachedRevealDirection::Right)
      ? panelW * (1.0F - m_attachedRevealProgress)
      : 0.0F;
  const float travelY = (m_attachedRevealDirection == AttachedRevealDirection::Up
                         || m_attachedRevealDirection == AttachedRevealDirection::Down)
      ? panelH * (1.0F - m_attachedRevealProgress)
      : 0.0F;

  float contentX = 0.0F;
  float contentY = 0.0F;
  switch (m_attachedRevealDirection) {
  case AttachedRevealDirection::Down:
    contentY = -travelY;
    break;
  case AttachedRevealDirection::Up:
    contentY = travelY;
    break;
  case AttachedRevealDirection::Right:
    contentX = -travelX;
    break;
  case AttachedRevealDirection::Left:
    contentX = travelX;
    break;
  }

  m_attachedRevealClipNode->setPosition(0.0F, 0.0F);
  m_attachedRevealClipNode->setFrameSize(w, h);

  if (m_attachedRevealContentNode != nullptr) {
    m_attachedRevealContentNode->setPosition(contentX, contentY);
    m_attachedRevealContentNode->setFrameSize(w, h);
  }
  if (m_panelShadowNode != nullptr) {
    m_panelShadowNode->setOpacity(m_attachedRevealProgress);
  }

  publishAttachedPanelGeometry(m_attachedRevealProgress);
  const int bodyX = m_panelInsetX + static_cast<int>(std::lround(contentX));
  const int bodyY = m_panelInsetY + static_cast<int>(std::lround(contentY));
  applyPanelCompositorBlur(
      bodyX, bodyY, static_cast<int>(m_panelVisualWidth), static_cast<int>(m_panelVisualHeight), 0, 0,
      static_cast<int>(std::lround(w)), static_cast<int>(std::lround(h))
  );
}

void PanelManager::applyDetachedReveal(float progress) {
  m_detachedRevealProgress = std::clamp(progress, 0.0F, 1.0F);
  if (m_attachedToBar || m_sceneRoot == nullptr) {
    if (!m_attachedToBar && m_surface != nullptr) {
      setBodyGlass(BodyGlass::None);
    }
    return;
  }

  const float surfaceW = m_sceneRoot->width();
  const float surfaceH = m_sceneRoot->height();
  // The reveal covers the card and its shadow bleed. For a content-fitted panel that is a
  // band of the taller slot surface; otherwise it is the whole surface.
  // During a hop two cards of different heights show, so it covers the slot.
  const bool band = m_contentFit.enabled && !m_hop.has_value();
  const float spanY = band ? static_cast<float>(m_panelInsetY - m_contentFit.slotInsetY) : 0.0F;
  const float spanH = band
      ? static_cast<float>(
            m_contentFit.slotInsetY + static_cast<std::int32_t>(m_panelVisualHeight) + m_detachedBleedBottom
        )
      : surfaceH;
  float clipX = 0.0F;
  float clipY = spanY;
  float clipW = surfaceW;
  float clipH = spanH;

  switch (m_detachedRevealDirection) {
  case AttachedRevealDirection::Down:
    clipH = std::round(spanH * m_detachedRevealProgress);
    break;
  case AttachedRevealDirection::Up:
    clipH = std::round(spanH * m_detachedRevealProgress);
    clipY = spanY + spanH - clipH;
    break;
  case AttachedRevealDirection::Right:
    clipW = std::round(surfaceW * m_detachedRevealProgress);
    break;
  case AttachedRevealDirection::Left:
    clipW = std::round(surfaceW * m_detachedRevealProgress);
    clipX = surfaceW - clipW;
    break;
  }

  if (m_detachedRevealClipNode != nullptr && m_detachedRevealContentNode != nullptr) {
    m_detachedRevealClipNode->setPosition(clipX, clipY);
    m_detachedRevealClipNode->setFrameSize(clipW, clipH);
    m_detachedRevealContentNode->setPosition(-clipX, -clipY);
    m_detachedRevealContentNode->setFrameSize(surfaceW, surfaceH);
  }

  showContentGate();
  const int extendX = m_morphExtend ? m_morphMarginX : 0;
  const int extendY = m_morphExtend ? m_morphMarginY : 0;
  const int extendUp = m_morphExtend ? m_morphMarginUp : 0;
  applyPanelCompositorBlur(
      m_panelInsetX - extendX, m_panelInsetY - extendUp, static_cast<int>(m_panelVisualWidth) + 2 * extendX,
      static_cast<int>(m_panelVisualHeight) + extendY + extendUp, static_cast<int>(std::lround(clipX)),
      static_cast<int>(std::lround(clipY)), static_cast<int>(std::lround(clipW)), static_cast<int>(std::lround(clipH))
  );
}

float PanelManager::panelRadius() const {
  const float scale = m_activePanel != nullptr ? m_activePanel->contentScale() : 1.0F;
  return m_attachedToBar ? Style::scaledRadiusXl(scale) : Style::scaledRadius(Tokens::componentSheetRadius, scale);
}

Radii PanelManager::bodyRadii() const {
  const CornerShapes corners = m_attachedToBar ? attached_panel::cornerShapes(m_attachedBarPosition) : CornerShapes{};
  const auto rounded = [radius = panelRadius()](CornerShape shape) {
    return shape == CornerShape::Convex ? radius : 0.0F;
  };
  return Radii{rounded(corners.tl), rounded(corners.tr), rounded(corners.br), rounded(corners.bl)};
}

float PanelManager::detachedBackgroundOpacity() const {
  return m_islandBackgroundOpacity.value_or(Style::islandGlass().tint);
}

void PanelManager::sendSheetStroke() {
  if (m_dsk == nullptr || !m_dsk->hasStrokeProperty() || m_attachedToBar) {
    return;
  }
  const Color c = resolveColorSpec(detachedBorder(detachedBackgroundOpacity()), m_sceneRoot.get());
  m_dsk->set(DskSurfaceClient::Property::Stroke, {c.r, c.g, c.b, c.a});
}

bool PanelManager::sheetShadowOn() const {
  return !m_attachedToBar && m_dsk != nullptr && m_config != nullptr &&
      ui::surface_shadow::enabled(true, m_config->config().shell.shadow);
}

// A clipped sheet's shadow is the compositor's: it follows the clip, which cuts the shell's own shadow node.
void PanelManager::setSheetElevation(bool on) {
  if (m_dsk == nullptr || on == m_sheetElevated) {
    return;
  }
  m_sheetElevated = on;
  m_dsk->set(DskSurfaceClient::Property::Elevation, {on ? kSheetShadowLevel : 0.0, 0.0, 0.0, 0.0});
  if (m_panelShadowNode != nullptr) {
    m_panelShadowNode->setVisible(ownShadowOn());
  }
}

bool PanelManager::ownShadowOn() const {
  // The compositor draws the shadow of role glass, of an elevated sheet and of glass pieces.
  const bool compositorShadow = roleGlass() || m_sheetElevated || piecesActive();
  return !compositorShadow && m_config != nullptr && ui::surface_shadow::enabled(true, m_config->config().shell.shadow);
}

// At rest a sheet keeps its clip on the sheet rect, so the compositor shadow stays on it; pieces have no sheet clip.
void PanelManager::restSheetClip() {
  using Property = DskSurfaceClient::Property;
  if (m_dsk == nullptr) {
    return;
  }
  const bool shadow = sheetShadowOn() && !piecesActive();
  const bool sheet = shadow || m_modeCard.has_value();
  m_restClip = sheet ? detachedSheetRect() : DskSurfaceClient::Value{};
  m_dsk->set(Property::Clip, m_restClip);
  m_dsk->set(Property::Radius, {sheet ? static_cast<double>(panelRadius()) : 0.0, 0.0, 0.0, 0.0});
  // The sheet draws its own hairline at rest; the compositor stroke would double it.
  if (sheet && m_dsk->hasStrokeProperty()) {
    m_dsk->set(Property::Stroke, {0.0, 0.0, 0.0, 0.0});
  }
  setSheetElevation(shadow);
}

// Role glass draws its own edge. Older sheet glass has a specular rim, which adds white light and shows nothing over a
// white backdrop, so its hairline stays in light mode.
ColorSpec PanelManager::detachedBorder(float backgroundOpacity) const {
  if (piecesActive() || roleGlass()) {
    return clearColorSpec();
  }
  const float keep = isLightPalette() ? 1.0F : 0.0F;
  return scaleAlpha(shell::panel_surface::borderColor(m_config, backgroundOpacity), keep);
}

ColorSpec PanelManager::detachedFill() const {
  // The compositor draws the tint (dsk v9); without it the sheet paints the slider tint.
  return compositorTint() || piecesActive() ? clearColorSpec() : colorSpecFromRole(materialRole(), sheetTintAlpha());
}

bool PanelManager::piecesActive() const {
  return m_dsk != nullptr && m_dsk->hasShapes() && m_activePanel != nullptr
      && (m_hop.has_value() || m_activePanel->usesGlassPieces());
}

void PanelManager::syncGlassPieces(bool material) {
  const bool active = piecesActive() && m_sceneRoot != nullptr;
  if (active != m_piecesShown) {
    m_piecesShown = active;
    // The sheet chrome (fill, hairline, shadow) shows only while the panel has no pieces.
    if (!m_attachedToBar && m_bgNode != nullptr && m_config != nullptr) {
      auto* bg = static_cast<Box*>(m_bgNode);
      bg->setFill(detachedFill());
      bg->setBorder(detachedBorder(detachedBackgroundOpacity()), shell::panel_surface::borderWidth(m_config));
    }
    if (m_panelShadowNode != nullptr) {
      m_panelShadowNode->setVisible(ownShadowOn());
    }
    sendSheetStroke();
    reapplyBodyGlass();
    if (m_sheetElevated && (active || m_morphSettled) && !m_morphClipRunning && !m_cardClipRunning && !closing()) {
      restSheetClip();
    }
  }
  if (!active) {
    m_pieceShapes.clear();
    m_pieceClips.clear();
    m_pieceOpacity.clear();
    m_pieceRects.clear();
    return;
  }
  struct Piece {
    DskSurfaceClient::Value clip;
    float radius;
    float opacity;
  };
  std::vector<Piece> pieces;
  // The hop's shape stands in for its piece.
  const Node* hopping = m_hop.has_value() ? m_hop->face.piece() : nullptr;
  // Clip rect in surface coordinates: x0, y0, x1, y1. A piece outside its clipping ancestors (another page) draws nothing.
  // A piece takes its node's scale (absolutePosition already maps it about the origin) and the opacity of its path. In
  // motion the node's own opacity is its content's, and PieceRest::v is how much its glass exists; the content node's is
  // always the content's.
  std::unordered_map<const Node*, DskSurfaceClient::Value> rects;
  bool offGrid = false;
  // Where content fades at the sides of a clip (a page on its way), the glass ends with it: it gets shorter there, its
  // end stays round, and a piece narrower than it is high fades.
  float fadeLeft = std::numeric_limits<float>::lowest();
  float fadeRight = std::numeric_limits<float>::max();
  const auto walk = [&](const auto& self, const Node& node, float x0, float y0, float x1, float y1, float alpha) -> void {
    if (!node.visible() || &node == hopping) {
      return;
    }
    const auto rest = m_pieceRest.find(&node);
    if (rest != m_pieceRest.end()) {
      alpha *= rest->second.v;
    } else if (&node != m_contentNode) {
      alpha *= node.opacity();
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(&node, x, y);
    if (const std::optional<float> radius = node.glassPiece()) {
      const float w = node.width() * node.scaleX();
      // Content is laid out at the height the sheet will have; a piece that is the sheet has the height it has now.
      const bool sheet = m_activePanel->pieceIsSheet() && m_contentNode != nullptr;
      const float height = sheet ? m_contentNode->height() : node.height();
      const float h = height * node.scaleY();
      const float corner = sheet ? m_activePanel->sheetPieceRadius(height) : *radius;
      const float scale = std::min(node.scaleX(), node.scaleY());
      const float l = std::max(x, x0);
      const float t = std::max(y, y0);
      const float r = std::min(x + w, x1);
      const float b = std::min(y + h, y1);
      if (r - l >= 1.0F && b - t >= 1.0F) {
        // A moving piece keeps the sub-pixel place its content has; at rest it sits on whole pixels.
        const float left = std::max(x, fadeLeft);
        const float shown = std::min(x + w, fadeRight) - left;
        if (shown < std::min(w, h)) {
          alpha *= std::max(0.0F, shown / std::min(w, h));
        }
        const DskSurfaceClient::Value rect{left, y, shown, h};
        const DskSurfaceClient::Value whole{std::round(left), std::round(y), std::round(shown), std::round(h)};
        const auto last = m_pieceRects.find(&node);
        const bool moving = last != m_pieceRects.end() && last->second != rect;
        offGrid = offGrid || (moving && rect != whole);
        rects.emplace(&node, rect);
        pieces.push_back({moving ? rect : whole, std::min(corner * scale, std::min(shown, h) * 0.5F), alpha});
      }
      return;
    }
    const float outerLeft = fadeLeft;
    const float outerRight = fadeRight;
    if (node.clipChildren()) {
      const DamageRect clip = node.clipBounds(Mat3::translation(x, y));
      x0 = std::max(x0, clip.x0);
      y0 = std::max(y0, clip.y0);
      x1 = std::min(x1, clip.x1);
      y1 = std::min(y1, clip.y1);
      if (node.fadesChildren() && node.edgeFadeHorizontal()) {
        fadeLeft = std::max(fadeLeft, clip.x0);
        fadeRight = std::min(fadeRight, clip.x1);
      }
    }
    for (const auto& child : node.children()) {
      self(self, *child, x0, y0, x1, y1, alpha);
    }
    fadeLeft = outerLeft;
    fadeRight = outerRight;
  };
  const float present = m_closeMotion == CloseMotion::Pieces ? m_contentGate : 1.0F;
  walk(walk, *m_sceneRoot, 0.0F, 0.0F, m_sceneRoot->width(), m_sceneRoot->height(), present);
  m_pieceRects = std::move(rects);
  if (offGrid) {
    // Deferred: this frame's own redraw ends with it, and a motion that ends here asks for no other.
    DeferredCall::callLaterIfAlive(m_alive, onSheet([this] {
      if (m_surface != nullptr) {
        m_surface->requestRedraw();
      }
    }));
  }
  if (m_hop.has_value()) {
    const std::array<float, 4>& s = m_hop->shape;
    pieces.push_back({{s[0], s[1], s[2], s[3]}, m_hop->radius, m_sceneRoot->opacity()});
  }

  // A pieces panel keeps one shape, transparent, once its last piece is gone (a close pour's tail): a surface with no
  // shape gets the compositor's whole-sheet glass.
  if (pieces.empty() && !m_pieceShapes.empty()) {
    m_pieceShapes.resize(1);
    m_pieceClips.resize(1);
    m_pieceOpacity.resize(1);
    if (m_pieceOpacity[0] != 0.0F) {
      m_pieceShapes[0]->set(DskSurfaceClient::Property::Opacity, {0.0, 0.0, 0.0, 0.0});
      m_pieceOpacity[0] = 0.0F;
    }
    return;
  }
  if (pieces.size() != m_pieceShapes.size()) {
    material = true;
  }
  while (m_pieceShapes.size() < pieces.size()) {
    auto shape = std::make_unique<DskShapeClient>(*m_dsk);
    shape->setOnInk(onSheet([this](glass::Ink ink, bool animate) { takeSheetInk(ink, animate); }));
    m_pieceShapes.push_back(std::move(shape));
    m_pieceClips.push_back({});
  }
  m_pieceShapes.resize(pieces.size());
  m_pieceClips.resize(pieces.size());
  m_pieceOpacity.resize(pieces.size(), -1.0F);
  const double level = glass::shadowLevel(sheetRole());
  for (std::size_t i = 0; i < pieces.size(); ++i) {
    DskShapeClient& shape = *m_pieceShapes[i];
    if (pieces[i].clip != m_pieceClips[i]) {
      shape.set(DskSurfaceClient::Property::Clip, pieces[i].clip);
      shape.set(DskSurfaceClient::Property::Radius, {pieces[i].radius, 0.0, 0.0, 0.0});
      m_pieceClips[i] = pieces[i].clip;
    }
    if (pieces[i].opacity != m_pieceOpacity[i]) {
      shape.set(DskSurfaceClient::Property::Opacity, {pieces[i].opacity, 0.0, 0.0, 0.0});
      m_pieceOpacity[i] = pieces[i].opacity;
    }
    if (material) {
      shape.set(DskSurfaceClient::Property::Elevation, {level, 0.0, 0.0, 0.0});
      // Concept C: each piece is its own glass with wallpaper between; pieces never melt into one outline.
      if (m_dsk->hasSoloProperty()) {
        shape.set(DskSurfaceClient::Property::Solo, {1.0, 0.0, 0.0, 0.0});
      }
      if (roleGlass()) {
        shape.set(DskSurfaceClient::Property::Role, DskSurfaceClient::roleValue(sheetRole()));
        continue;
      }
      sendPlainGlass(shape, *m_dsk, Style::islandGlass(), true, compositorTint(), m_sceneRoot.get());
    }
  }
  if (m_hop.has_value() && !m_pieceShapes.empty()) {
    // From the piece's plane to the sheet's.
    m_pieceShapes.back()->set(
        DskSurfaceClient::Property::Elevation, {std::lerp(level, kSheetShadowLevel, static_cast<double>(m_hop->grown)), 0.0, 0.0, 0.0}
    );
  }
}

void PanelManager::bindBackdrop() {
  if (m_dsk == nullptr) {
    return;
  }
  m_dsk->setOnHasClip(onSheet([this] { reapplyBodyGlass(); }));
  if (roleGlass()) {
    m_sheetInk = {};
    m_dsk->setOnInk(onSheet([this](glass::Ink ink, bool animate) { takeSheetInk(ink, animate); }));
    showSheetInk();
  }
  sendSheetGlass();
}

void PanelManager::refreshSheet() {
  showSheetInk();
  sendSheetGlass();
  if (!m_attachedToBar && m_bgNode != nullptr) {
    static_cast<Box*>(m_bgNode)->setFill(detachedFill());
  }
}

// The manager version, not m_dsk: the fill and the ink are built before the sheet's dsk client exists.
bool PanelManager::roleGlass() const {
  return wayland() != nullptr && DskSurfaceClient::managerHasGlassRoles(wayland()->dskSurfaceManager());
}

glass::Role PanelManager::sheetRole() const {
  return m_activePanel != nullptr ? m_activePanel->glassRole() : glass::Role::Panel;
}

void PanelManager::takeSheetInk(glass::Ink ink, bool animate) {
  m_sheetInk.take(ink);
  showSheetInk(animate);
  if (m_surface != nullptr) {
    m_surface->requestRedraw();
  }
}

void PanelManager::showSheetInk(bool animate) {
  if (m_sceneRoot == nullptr) {
    return;
  }
  if (roleGlass()) {
    m_sheetInk.show(*m_sceneRoot, sheetRole(), animate);
  } else {
    applyIslandTone(*m_sceneRoot);
  }
}

bool PanelManager::compositorTint() const {
  dsk_surface_manager_v1* manager = wayland() != nullptr ? wayland()->dskSurfaceManager() : nullptr;
  return roleGlass() || (DskSurfaceClient::managerHasTint(manager) && Style::compositorDrawsTint());
}

float PanelManager::sheetTintAlpha() const {
  if (Style::reduceTransparency()) {
    return glass::thickOpacity(m_attachedToBar ? m_attachedBackgroundOpacity : detachedBackgroundOpacity());
  }
  return Style::islandGlass().tint;
}

void PanelManager::sendSheetGlass() {
  sendBodyCard();
  if (m_dsk == nullptr || !m_dsk->hasLiquidProperty()) {
    return;
  }
  syncGlassPieces(true);
  if (roleGlass()) {
    m_dsk->set(DskSurfaceClient::Property::Role, DskSurfaceClient::roleValue(sheetRole()));
    return;
  }
  sendPlainGlass(*m_dsk, *m_dsk, Style::islandGlass(), true, compositorTint(), m_sceneRoot.get());
}

// Shell springs and compositor curves of one open use the same pair (proto motion.js S.open).
DskSurfaceClient::Curve PanelManager::openCurve() const {
  return DskSurfaceClient::Curve::SpringOpen;
}

const Tokens::Spring& PanelManager::openSpringToken() const {
  return Tokens::springOpen;
}

DskSurfaceClient::Value PanelManager::detachedSheetRect() const {
  return {
      static_cast<double>(m_panelInsetX), static_cast<double>(m_panelInsetY), static_cast<double>(m_panelVisualWidth),
      static_cast<double>(m_panelVisualHeight)
  };
}

DskSurfaceClient::Value PanelManager::targetSheetRect() const {
  DskSurfaceClient::Value rect = detachedSheetRect();
  if (m_contentFit.enabled && m_contentFit.targetHeight > 0 && !m_hop.has_value()) {
    const std::uint32_t height = std::min(m_contentFit.targetHeight, std::max(1U, m_contentFit.slotHeight));
    rect[1] = m_contentFit.slotInsetY + cardOffset(height);
    rect[3] = height;
  }
  return rect;
}

std::int32_t PanelManager::cardOffset(std::uint32_t height) const {
  const auto slack = static_cast<std::int32_t>(m_contentFit.slotHeight - height);
  switch (m_contentFit.align) {
  case CardAlign::Start: return 0;
  case CardAlign::End: return slack;
  case CardAlign::Center: return slack / 2;
  case CardAlign::Island: return std::clamp(m_contentFit.desiredTopY - m_contentFit.slotOutputY, 0, slack);
  }
  return 0;
}

void PanelManager::launchFrom(const Node& node) const {
  if (m_dsk == nullptr) {
    return;
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(&node, x, y);
  (void)m_dsk->launchFrom(
      static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y)), static_cast<int>(std::lround(node.width())),
      static_cast<int>(std::lround(node.height()))
  );
}

void PanelManager::startContentGate() {
  if (!MotionService::instance().enabled() || m_contentNode == nullptr) {
    m_contentGate = 1.0F;
    return;
  }
  m_contentGate = 0.0F;
  m_contentWaits = true;
  m_contentNode->setOpacity(0.0F);
}

void PanelManager::passContentGate() {
  if (std::exchange(m_contentWaits, false)) {
    fadeContent(true);
  }
}

void PanelManager::fadeContent(bool in) {
  m_contentFade = m_animations->drive(
      m_contentFade, m_contentGate, in ? 1.0F : 0.0F, fadeSpring(in), onSheet([this](float v) {
        m_contentGate = v;
        showContentGate();
        if (m_surface != nullptr) {
          m_surface->requestRedraw();
        }
      }),
      {}, m_sceneRoot.get()
  );
}

void PanelManager::showContentGate() {
  if (m_contentNode != nullptr) {
    const float reveal = m_attachedToBar ? 1.0F : panelRevealContentOpacity(m_detachedRevealProgress);
    m_contentNode->setOpacity(reveal * m_contentGate);
  }
}

bool PanelManager::startDetachedMorph() {
  using Property = DskSurfaceClient::Property;
  wl_surface* source = std::exchange(m_morphSource, nullptr);
  dsk_surface_manager_v1* manager = wayland() != nullptr ? wayland()->dskSurfaceManager() : nullptr;
  if (source == nullptr || !WaylandSurface::isLive(source) || manager == nullptr || m_wlSurface == nullptr || m_activePanel == nullptr ||
      !ensureDsk()) {
    return false;
  }
  sendSheetStroke();
  setSheetElevation(sheetShadowOn() && !piecesActive());
  m_morphSettled = false;
  const auto& r = m_morphSourceRect;
  if (!m_dsk->setClipFrom(source, {r[0], r[1], r[2], r[3]})) {
    m_dsk = nullptr;
    return false;
  }
  // The sheet is drawn once at full size; the compositor grows its clip and corners out of the island.
  m_morphExtend = true;
  placePanelChrome();
  applyDetachedReveal(1.0F);
  m_morphSourceRadius = std::min(r[2], r[3]) * 0.5F;
  m_dsk->set(Property::Radius, {m_morphSourceRadius, 0.0, 0.0, 0.0});
  // The shape fades in while it grows, the mirror of the return; opaque from frame 1, the denser sheet glass covered
  // the island as an empty pill.
  m_dsk->set(Property::Opacity, {0.0, 0.0, 0.0, 0.0});
  if (!m_gestureTracker.expired()) {
    // The finger drives it: bind once the compositor reports where the island sits in this surface.
    m_dsk->setOnClipMapped(onSheet([this](const DskSurfaceClient::Value& clip) { bindTrackerOpen(clip); }));
    return true;
  }
  startContentGate();
  m_dsk->animate(Property::Opacity, DskSurfaceClient::Curve::SpringEffectsFast, {1.0, 0.0, 0.0, 0.0});
  m_dsk->animate(Property::Radius, openCurve(), {panelRadius(), 0.0, 0.0, 0.0});
  animateMorphClip(openCurve());
  m_morphClipRunning = true;
  m_morphProgress = 0.0F;
  driveContentMorph(1.0F, true);
  return true;
}

void PanelManager::fadeSheet(bool in, std::function<void()> onDone) {
  if (m_dsk == nullptr) {
    fadeSceneRoot(in, std::move(onDone));
    return;
  }
  using Curve = DskSurfaceClient::Curve;
  m_dsk->animate(
      DskSurfaceClient::Property::Opacity, in ? Curve::SpringEffects : Curve::SpringEffectsFast,
      {in ? 1.0 : 0.0, 0.0, 0.0, 0.0}, [done = std::move(onDone)](DskSurfaceClient::EndReason) {
        if (done) {
          done();
        }
      }
  );
}

void PanelManager::fadeSceneRoot(bool in, std::function<void()> onDone) {
  m_rootFade = m_animations->drive(
      m_rootFade, m_sceneRoot->opacity(), in ? 1.0F : 0.0F, fadeSpring(in),
      onSheet([this](float v) { m_sceneRoot->setOpacity(v); }), std::move(onDone), m_sceneRoot.get()
  );
}

desk::motion::SpringConfig PanelManager::fadeSpring(bool in) {
  return Style::spring(in ? Tokens::springFade : Tokens::springFadeOut);
}

// translate that keeps the sheet's anchor corner fixed while the surface scales about its center
DskSurfaceClient::Value PanelManager::detachedScaleShift(double scale) const {
  const DskSurfaceClient::Value sheet = detachedSheetRect();
  const double sw = m_sceneRoot != nullptr ? m_sceneRoot->width() : 0.0;
  const double sh = m_sceneRoot != nullptr ? m_sceneRoot->height() : 0.0;
  const double cx = sheet[0] + sheet[2] * 0.5;
  const double cy = sheet[1] + sheet[3] * 0.5;
  const bool centered = std::abs(cx - sw * 0.5) < sw * 0.1;
  const double ax = centered ? cx : (cx < sw * 0.5 ? sheet[0] : sheet[0] + sheet[2]);
  const double ay = cy < sh * 0.5 ? sheet[1] : sheet[1] + sheet[3];
  return {(1.0 - scale) * (ax - sw * 0.5), (1.0 - scale) * (ay - sh * 0.5), 0.0, 0.0};
}

bool PanelManager::ensureDsk() {
  if (m_dsk == nullptr && m_surface != nullptr) {
    m_dsk = m_surface->dsk();
    if (m_dsk != nullptr) {
      bindBackdrop();
    }
  }
  return m_dsk != nullptr;
}

// The pour itself starts after the first layout (buildScene): it needs the pieces' rest boxes.
bool PanelManager::startPiecesOpen() {
  if (!ensureDsk() || !piecesActive() || m_attachedToBar || m_sceneRoot == nullptr || !MotionService::instance().enabled()) {
    return false;
  }
  m_morphSource = nullptr;
  applyDetachedReveal(1.0F);
  m_contentGate = 1.0F;
  showContentGate();
  return true;
}

bool PanelManager::startPiecesClose() {
  // A hop's shape is no piece that could pour: the sheet fades as one.
  if (!piecesActive() || m_hop.has_value() || m_attachedToBar || m_sceneRoot == nullptr ||
      !MotionService::instance().enabled() || m_scaleFrom.has_value()) {
    return false;
  }
  m_closeMotion = CloseMotion::Pieces;
  pourPieces(false);
  // The surface goes once its pieces have faded; the spring runs beside them so a rebuilt piece cannot hold it open.
  m_closeEnd = m_animations->animateSpring(1.0F, 0.0F, fadeSpring(false), [](float) {}, closeEnd(), m_sceneRoot.get());
  return true;
}

PanelManager::PieceRest& PanelManager::pieceRest(Node& piece, bool open) {
  return m_pieceRest.try_emplace(&piece, PieceRest{piece.scaleX(), piece.scaleY(), open ? 0.0F : 1.0F})
      .first->second;
}

// proto flow.js openCC / closeCC: a piece travels part of its distance to the panel's pour anchor (Panel::piecePour),
// scales up and fades in; entries stagger, exits do not.
std::vector<Node*> PanelManager::visiblePieces() const {
  std::vector<Node*> pieces;
  // A piece on a page beside the shown one stays out: the pour's offset would carry it into view. One already in motion
  // stays in until it lands. The sheet's own clip is still moving here, so it leaves nothing out.
  const auto collect = [&](const auto& self, Node& node, float x0, float x1) -> void {
    if (!node.visible()) {
      return;
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(&node, x, y);
    if (node.glassPiece().has_value()) {
      if (m_pieceRest.contains(&node) || std::min(x + node.width(), x1) - std::max(x, x0) >= 1.0F) {
        pieces.push_back(&node);
      }
      return;
    }
    if (node.clipChildren() && &node != m_contentNode) {
      const DamageRect clip = node.clipBounds(Mat3::translation(x, y));
      x0 = std::max(x0, clip.x0);
      x1 = std::min(x1, clip.x1);
    }
    for (const auto& child : node.children()) {
      self(self, *child, x0, x1);
    }
  };
  if (m_sceneRoot != nullptr) {
    collect(collect, *m_sceneRoot, std::numeric_limits<float>::lowest(), std::numeric_limits<float>::max());
  }
  return pieces;
}

// Gated content waits until the grow has covered content_gate of its travel; ungated content fades with the glass.
void PanelManager::fadePiecesIn(bool gated) {
  for (Node* piece : visiblePieces()) {
    piece->setOpacity(0.0F);
    PieceRest& rest = pieceRest(*piece, true);
    rest.v = 0.0F;
    rest.contentWaits = true;
    fadePieceGlass(*piece);
  }
  const auto fadeIn = [this, gated] {
    int index = 0;
    for (Node* piece : visiblePieces()) {
      fadePieceContent(*piece, gated ? index++ : 0);
    }
  };
  if (!gated) {
    fadeIn();
    return;
  }
  // It passes during a close too: a reopen needs the pieces' content there, under the content fade.
  m_animations->animateGated(
      0.0F, 1.0F, Style::spring(openSpringToken()), [](float) {}, Tokens::motionContentGate, onSheet(fadeIn), {},
      m_sceneRoot.get()
  );
}

void PanelManager::fadePieceGlass(Node& piece) {
  PieceRest& rest = pieceRest(piece, true);
  rest.motion = m_animations->drive(
      rest.motion, rest.v, 1.0F, fadeSpring(true), onSheet([this, node = &piece](float v) {
        if (const auto it = m_pieceRest.find(node); it != m_pieceRest.end()) {
          it->second.v = v;
        }
        if (m_surface != nullptr) {
          m_surface->requestRedraw();
        }
      }),
      onSheet([this, node = &piece] { landPiece(node, &PieceRest::motion); }), &piece
  );
}

void PanelManager::fadePieceContent(Node& piece, int staggerIndex) {
  const auto it = m_pieceRest.find(&piece);
  if (it == m_pieceRest.end() || !std::exchange(it->second.contentWaits, false)) {
    return;
  }
  it->second.content = m_animations->animateStaggered(
      staggerIndex, piece.opacity(), 1.0F, fadeSpring(true), onSheet([this, node = &piece](float v) {
        node->setOpacity(v);
        if (m_surface != nullptr) {
          m_surface->requestRedraw();
        }
      }),
      onSheet([this, node = &piece] { landPiece(node, &PieceRest::content); }), &piece
  );
}

void PanelManager::landPiece(const Node* piece, AnimationManager::Id PieceRest::* part) {
  const auto it = m_pieceRest.find(piece);
  if (it == m_pieceRest.end()) {
    return;
  }
  PieceRest& rest = it->second;
  rest.*part = 0;
  if (rest.motion == 0 && rest.content == 0 && !rest.contentWaits) {
    m_pieceRest.erase(it);
  }
}

void PanelManager::pourPieces(bool open) {
  const Panel::PiecePour pour = m_activePanel != nullptr ? m_activePanel->piecePour() : Panel::PiecePour{};
  const std::vector<Node*> pieces = visiblePieces();
  std::erase_if(m_pieceRest, [&](const auto& entry) { return std::ranges::find(pieces, entry.first) == pieces.end(); });
  // The grow is the open itself; a later pour (back from a card) pours the pieces in place.
  if (pour.motion == Panel::PourMotion::Grow && m_growSourceOutput.has_value() && open && !m_scaleFrom.has_value() &&
      startGrowOpen()) {
    return;
  }
  if (pour.motion == Panel::PourMotion::Scale && open && !m_scaleFrom.has_value() &&
      startScaleOpen({kScaleOpenFrom, detachedScaleShift(kScaleOpenFrom)}, ScaleOpenFade::Pieces)) {
    return;
  }
  struct Rest {
    Node* node;
    PieceRest* rest;
    float ax, ay; // in the scene
  };
  std::vector<Rest> rests;
  float right = 0.0F;
  float left = std::numeric_limits<float>::max();
  for (Node* piece : pieces) {
    // The place layout gives it, whatever scale and offset a running pour has left on it.
    float ax = 0.0F;
    float ay = 0.0F;
    Node::absolutePosition(piece->parent(), ax, ay);
    ax += piece->x();
    ay += piece->y();
    rests.push_back({piece, &pieceRest(*piece, open), ax, ay});
    right = std::max(right, ax + piece->width());
    left = std::min(left, ax);
  }
  // proto: the pieces pour toward the source's top and the edge on its side; without a source, the panel's side and the
  // surface top.
  float top = 0.0F;
  bool towardLeft = pour.towardLeft;
  if (m_growSourceOutput.has_value()) {
    const std::array<float, 4>& src = *m_growSourceOutput;
    const float group = (left + right) * 0.5F;
    left = src[0] - m_panelSurfaceOrigin[0];
    towardLeft = left + src[2] * 0.5F < group;
    right = left + src[2];
    top = src[1] - m_panelSurfaceOrigin[1];
  }
  // Reduced motion crosses the pieces in place (rulebook 7.8).
  const bool moves = !MotionService::instance().reduced();
  int index = 0;
  for (const Rest& r : rests) {
    Node* piece = r.node;
    const float anchorX = towardLeft ? left : right - piece->width();
    const float offX = moves ? (anchorX - r.ax) * pour.xShare : 0.0F;
    const float offY = moves ? (top - r.ay) * pour.yShare - pour.lift : 0.0F;
    const auto apply = [this, piece, scaleX = r.rest->scaleX, scaleY = r.rest->scaleY, offX, offY,
                        fromScale = moves ? pour.fromScale : 1.0F](float v) {
      if (auto it = m_pieceRest.find(piece); it != m_pieceRest.end()) {
        it->second.v = v;
      }
      piece->setTranslation(offX * (1.0F - v), offY * (1.0F - v));
      // The piece's own scale (a stack's back card) multiplies the pour's.
      const float s = std::lerp(fromScale, 1.0F, v);
      piece->setScale(scaleX * s, scaleY * s);
      if (v >= Tokens::motionContentGate) {
        fadePieceContent(*piece);
      }
      if (m_surface != nullptr) {
        m_surface->requestRedraw();
      }
    };
    const bool starts = open && r.rest->motion == 0 && r.rest->v <= 0.0F;
    if (starts) {
      piece->setOpacity(0.0F);
      r.rest->contentWaits = true;
    }
    apply(r.rest->v);
    std::function<void()> settled;
    if (open) {
      settled = onSheet([this, piece] { landPiece(piece, &PieceRest::motion); });
    }
    const Tokens::Spring& spring = open ? (moves ? Tokens::springOpen : Tokens::springFade) : Tokens::springClose;
    if (starts) {
      r.rest->motion =
          m_animations->animateStaggered(index++, 0.0F, 1.0F, Style::spring(spring), onSheet(apply), settled, piece);
    } else {
      r.rest->motion = m_animations->drive(
          r.rest->motion, r.rest->v, open ? 1.0F : 0.0F, Style::spring(spring), onSheet(apply), settled, piece
      );
    }
  }
}

bool PanelManager::startDetachedScaleOpen() {
  return startScaleOpen({kScaleOpenFrom, detachedScaleShift(kScaleOpenFrom)});
}

// proto motion.js M.grow / M.ret: the whole panel translates and scales from the source rect to its rest box and fades in;
// the close returns it there. The compositor moves the surface, so pieces past its edge (the bar above) never clip.
bool PanelManager::startGrowOpen() {
  if (m_sceneRoot == nullptr || !m_growSourceOutput.has_value()) {
    return false;
  }
  float left = std::numeric_limits<float>::max();
  float top = std::numeric_limits<float>::max();
  float right = std::numeric_limits<float>::lowest();
  float bottom = std::numeric_limits<float>::lowest();
  for (const Node* node : visiblePieces()) {
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(node, x, y);
    left = std::min(left, x);
    top = std::min(top, y);
    right = std::max(right, x + node->width());
    bottom = std::max(bottom, y + node->height());
  }
  if (right <= left || bottom <= top) {
    return false;
  }
  const std::array<float, 4>& src = *m_growSourceOutput;
  const double scale = std::max(
      static_cast<double>(Tokens::motionGrowMinScale),
      std::max(src[2] / static_cast<double>(right - left), src[3] / static_cast<double>(bottom - top))
  );
  // A point p lands on c + scale * (p - c) + shift (c: the surface centre); the group centre lands on the source centre.
  const double cx = m_sceneRoot->width() * 0.5;
  const double cy = m_sceneRoot->height() * 0.5;
  const double srcCx = src[0] - m_panelSurfaceOrigin[0] + src[2] * 0.5;
  const double srcCy = src[1] - m_panelSurfaceOrigin[1] + src[3] * 0.5;
  const double gx = (left + right) * 0.5;
  const double gy = (top + bottom) * 0.5;
  return startScaleOpen(
      {scale, {srcCx - cx - scale * (gx - cx), srcCy - cy - scale * (gy - cy), 0.0, 0.0}}, ScaleOpenFade::GatedPieces
  );
}

bool PanelManager::startScaleOpen(ScaleFrom from, ScaleOpenFade fade) {
  using Property = DskSurfaceClient::Property;
  dsk_surface_manager_v1* manager = wayland() != nullptr ? wayland()->dskSurfaceManager() : nullptr;
  if (manager == nullptr || m_wlSurface == nullptr || m_activePanel == nullptr || !MotionService::instance().enabled() ||
      !ensureDsk()) {
    return false;
  }
  applyDetachedReveal(1.0F);
  // The compositor fades the whole surface in, so the content shows from the first frame; the 35 % gate (rulebook
  // 7.4) is only for content inside a growing shape.
  m_contentGate = 1.0F;
  showContentGate();
  m_dsk->set(Property::Scale, {from.scale, 0.0, 0.0, 0.0});
  m_dsk->set(Property::Translate, from.shift);
  m_scaleFrom = from;
  m_dsk->animate(Property::Scale, openCurve(), {1.0, 0.0, 0.0, 0.0});
  m_dsk->animate(Property::Translate, openCurve(), {0.0, 0.0, 0.0, 0.0});
  if (fade != ScaleOpenFade::Surface) {
    // The pieces are the only fade: a group fade under them multiplied both and hid the first 130 ms (laptop).
    m_dsk->set(Property::Opacity, {1.0, 0.0, 0.0, 0.0});
    fadePiecesIn(fade == ScaleOpenFade::GatedPieces);
    return true;
  }
  // The compositor draws the glass in the frame it samples the backdrop, so the open starts at once.
  m_dsk->set(Property::Opacity, {0.0, 0.0, 0.0, 0.0});
  m_dsk->animate(Property::Opacity, DskSurfaceClient::Curve::SpringEffects, {1.0, 0.0, 0.0, 0.0});
  return true;
}

bool PanelManager::startDetachedScaleClose() {
  using Property = DskSurfaceClient::Property;
  using Curve = DskSurfaceClient::Curve;
  using EndReason = DskSurfaceClient::EndReason;
  if (m_dsk == nullptr) {
    return false;
  }
  m_closeMotion = CloseMotion::Scale;
  // A sheet whose pieces are gone (a detail page) has no shape to return to: it shrinks in place (rulebook 7.5).
  const ScaleFrom to = m_scaleFrom.value_or(ScaleFrom{kScaleOpenFrom, detachedScaleShift(kScaleOpenFrom)});
  m_dsk->animate(Property::Translate, Curve::SpringClose, to.shift);
  m_dsk->animate(Property::Scale, Curve::SpringClose, {to.scale, 0.0, 0.0, 0.0});
  // The surface goes once it has faded: the rest of the way back shows nothing.
  m_dsk->animate(Property::Opacity, Curve::SpringEffectsFast, {0.0, 0.0, 0.0, 0.0}, [end = closeEnd()](EndReason) {
    end();
  });
  return true;
}

void PanelManager::animateMorphClip(DskSurfaceClient::Curve curve) {
  m_morphClipTarget = targetSheetRect();
  m_dsk->animate(
      DskSurfaceClient::Property::Clip, curve, m_morphClipTarget,
      onSheet([this](DskSurfaceClient::EndReason reason) {
        if (reason == DskSurfaceClient::EndReason::Finished) {
          settleDetachedMorph();
        }
      })
  );
}

namespace {
  std::array<float, 4> sceneRect(const Node& node) {
    std::array<float, 4> rect{0.0F, 0.0F, node.width() * node.scaleX(), node.height() * node.scaleY()};
    Node::absolutePosition(&node, rect[0], rect[1]);
    return rect;
  }

  std::array<float, 4> toFloats(const DskSurfaceClient::Value& v) {
    return {static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2]), static_cast<float>(v[3])};
  }
} // namespace

bool PanelManager::hopSheet(bool open, SheetHop face) {
  const MotionService& motion = MotionService::instance();
  const bool moves = !m_attachedToBar && m_dsk != nullptr && m_dsk->hasShapes() && m_sceneRoot != nullptr && !closing()
      && !m_morphClipRunning && motion.enabled() && !motion.reduced();
  const Node* piece = moves ? face.piece() : nullptr;
  // Only a panel that shows its pieces has one to grow from.
  if (piece == nullptr || (open && !piecesActive())) {
    dropSheetHop();
    return false;
  }

  if (!m_hop.has_value()) {
    if (m_contentFit.enabled) {
      m_animations->cancel(std::exchange(m_contentFit.animation, 0));
      (void)setCardHeight(m_contentFit.targetHeight);
    }
    m_cardClipRunning = false;
    m_hop.emplace();
    m_hop->page = toFloats(detachedSheetRect());
    m_hop->grown = open ? 0.0F : 1.0F;
    m_hop->from = sceneRect(*piece);
    m_hop->shape = open ? m_hop->from : m_hop->page;
    m_hop->radius = open ? piece->glassPiece().value_or(0.0F) : panelRadius();
    m_hop->measured = !open;
    // The shape is the glass now: no sheet clip, and the whole slot can show pixels.
    placePanelChrome();
    restSheetClip();
    applyDetachedReveal(m_detachedRevealProgress);
    sendCardBand();
  } else if (open && piece != m_hop->face.piece()) {
    m_hop->from = sceneRect(*piece);
    m_hop->measured = false;
  }
  Hop& hop = *m_hop;
  hop.fromRadius = piece->glassPiece().value_or(0.0F);
  hop.face = std::move(face);
  hop.open = open;
  hop.turnedAt = hop.grown;
  hop.turned = true;

  Threshold unit = Threshold::px(std::max(hop.page[2], hop.page[3]));
  unit.clamp01 = false;
  hop.motion = m_animations->drive(
      hop.motion, hop.grown, open ? 1.0F : 0.0F, Style::spring(open ? openSpringToken() : Tokens::springClose),
      onSheet([this](float grown) {
        m_hop->grown = grown;
        if (!m_hop->turned) {
          placeSheetHop();
        }
      }),
      onSheet([this] {
        if (closing()) {
          m_hop->landed = true;
        } else {
          finishSheetHop();
        }
      }),
      m_sceneRoot.get(), 0.0F, unit
  );
  if (m_surface != nullptr) {
    m_surface->requestLayout();
  }
  requestFrameTick();
  return true;
}

void PanelManager::routeSheetHop() {
  Hop& hop = *m_hop;
  if (hop.open) {
    hop.page = toFloats(detachedSheetRect());
    hop.measured = true;
  } else {
    // The pieces have to be back on their own places before the shape can head for one of them.
    placeSheetHop();
    if (const Node* piece = hop.face.piece(); piece != nullptr) {
      hop.from = sceneRect(*piece);
      hop.fromRadius = piece->glassPiece().value_or(0.0F);
    }
  }
  if (std::exchange(hop.turned, false)) {
    for (std::size_t i = 0; i < hop.carry.size(); ++i) {
      hop.carry[i] = hop.shape[i] - std::lerp(hop.from[i], hop.page[i], hop.grown);
    }
  }
  placeSheetHop();
}

void PanelManager::placeSheetHop() {
  Hop& hop = *m_hop;
  const float way = (hop.open ? 1.0F : 0.0F) - hop.turnedAt;
  const float travel = std::abs(way) < 0.001F ? 1.0F : std::clamp((hop.grown - hop.turnedAt) / way, 0.0F, 1.0F);
  if (!hop.turned) {
    for (std::size_t i = 0; i < hop.shape.size(); ++i) {
      hop.shape[i] = std::lerp(hop.from[i], hop.page[i], hop.grown) + hop.carry[i] * (1.0F - travel);
    }
    hop.shape[2] = std::max(hop.shape[2], 1.0F);
    hop.shape[3] = std::max(hop.shape[3], 1.0F);
  }
  const float grown = std::clamp(hop.grown, 0.0F, 1.0F);
  hop.radius = std::min(std::lerp(hop.fromRadius, panelRadius(), grown), std::min(hop.shape[2], hop.shape[3]) * 0.5F);
  hop.face.frame({.shape = hop.shape, .page = hop.page, .grown = grown, .travel = travel});
  if (m_surface != nullptr) {
    m_surface->requestRedraw();
  }
}

void PanelManager::finishSheetHop() {
  const Hop hop = std::move(*m_hop);
  dropSheetHop();
  hop.face.ended(hop.open);
}

void PanelManager::dropSheetHop() {
  if (!m_hop.has_value()) {
    return;
  }
  m_animations->cancel(m_hop->motion);
  m_hop.reset();
  placePanelChrome();
  restSheetClip();
  applyDetachedReveal(m_detachedRevealProgress);
  sendCardBand();
  if (m_surface != nullptr) {
    m_surface->requestLayout();
  }
  requestFrameTick();
}

void PanelManager::returnToPieces() {
  if (piecesActive() && !m_attachedToBar && m_sceneRoot != nullptr && MotionService::instance().enabled()) {
    pourPieces(true);
  }
}

// The content rests at the card's new top at once: this shows it `by` px lower and brings it there with the card's edge.
void PanelManager::slideContent(float by, const desk::motion::SpringConfig& spring) {
  if (by == 0.0F || m_contentNode == nullptr) {
    return;
  }
  const float speed = m_animations->velocity(m_contentFit.slide);
  m_animations->cancel(m_contentFit.slide);
  const auto show = [this](float y) {
    if (m_contentNode != nullptr) {
      m_contentNode->setTranslation(m_contentNode->translationX(), y);
      requestRedraw();
    }
  };
  const float from = m_contentNode->translationY() + by;
  show(from);
  m_contentFit.slide = m_animations->drive(
      0, from, 0.0F, spring, onSheet(show), onSheet([this] { m_contentFit.slide = 0; }), m_sceneRoot.get(), speed, Unit::Px
  );
}

bool PanelManager::morphCardHeight(std::uint32_t target, float slide) {
  using Property = DskSurfaceClient::Property;
  if (m_attachedToBar || m_dsk == nullptr || closing() || !MotionService::instance().enabled()) {
    return false;
  }
  const bool pieceSheet = piecesActive() && !m_hop.has_value() && m_activePanel->pieceIsSheet();
  if (pieceSheet && !m_morphClipRunning) {
    return false; // the piece itself takes each height, so its rim and shadow go along
  }
  if (m_contentFit.animation != 0) {
    m_animations->cancel(m_contentFit.animation);
    m_contentFit.animation = 0;
  }
  if (piecesActive() && !pieceSheet) {
    // No sheet shows an edge that could move, and the clip and shadow of the sheet before would cut and frame the pieces.
    m_cardClipRunning = false;
    restSheetClip();
    if (setCardHeight(target)) {
      placePanelChrome();
    }
    slideContent(slide, Style::spring(Tokens::springMove));
    return true;
  }
  // Spring move, as the rows inside reflow (ListReflow).
  constexpr auto kCurve = DskSurfaceClient::Curve::SpringStandard;
  if (m_morphClipRunning) {
    // The open's clip goes on to the new height; while the content still scales with it, on the content's spring.
    const bool scales = m_morphProgress < 0.99F;
    animateMorphClip(scales ? openCurve() : kCurve);
    if (target > m_panelVisualHeight && setCardHeight(target)) {
      placePanelChrome();
    }
    slideContent(slide, Style::spring(scales ? openSpringToken() : Tokens::springMove));
    return true;
  }
  const auto radiusFor = [this](const DskSurfaceClient::Value& rect) {
    return std::min(static_cast<double>(panelRadius()), rect[3] / 2.0);
  };
  if (!m_cardClipRunning) {
    const DskSurfaceClient::Value from = detachedSheetRect();
    sendSheetStroke();
    setSheetElevation(sheetShadowOn() && !piecesActive());
    m_dsk->set(Property::Clip, from);
    m_dsk->set(Property::Radius, {radiusFor(from), 0.0, 0.0, 0.0});
  }
  // The card is drawn at the larger height; the clip reveals or hides it, so the shape, its blur and the content
  // move as one. A shrink keeps the tall card until the clip lands.
  if (target > m_panelVisualHeight && setCardHeight(target)) {
    placePanelChrome();
  }
  slideContent(slide, Style::spring(Tokens::springMove));
  const DskSurfaceClient::Value to = targetSheetRect();
  m_cardClipRunning = true;
  m_dsk->animate(Property::Radius, kCurve, {radiusFor(to), 0.0, 0.0, 0.0});
  m_dsk->animate(Property::Clip, kCurve, to, onSheet([this, target](DskSurfaceClient::EndReason reason) {
    if (reason != DskSurfaceClient::EndReason::Finished || m_dsk == nullptr || closing()) {
      return;
    }
    m_cardClipRunning = false;
    if (setCardHeight(target)) {
      placePanelChrome();
    }
    restSheetClip();
    if (m_surface != nullptr) {
      m_surface->requestRedraw();
    }
  }));
  return true;
}

void PanelManager::driveContentMorph(float target, bool open) {
  if (!MotionService::instance().enabled() || m_sceneRoot == nullptr) {
    m_morphProgress = target;
    applyContentMorph();
    return;
  }
  // Same spring and start frame as the compositor's clip, so the content stays fitted to the shape.
  m_morphProgressId = m_animations->drive(
      m_morphProgressId, m_morphProgress, target, Style::spring(open ? openSpringToken() : Tokens::springClose),
      onSheet([this, open](float v) {
        m_morphProgress = v;
        applyContentMorph();
        if (open && v >= Tokens::motionContentGate) {
          passContentGate();
        }
      }),
      onSheet([this] { m_morphProgressId = 0; }), m_sceneRoot.get(), 0.0F, Unit::Progress, true
  );
}

void PanelManager::applyContentMorph() {
  if (m_contentNode == nullptr) {
    return;
  }
  const DskSurfaceClient::Value sheet = detachedSheetRect();
  const float sheetW = static_cast<float>(sheet[2]);
  const float sheetH = static_cast<float>(sheet[3]);
  if (sheetW <= 0.0F || sheetH <= 0.0F || m_morphProgress >= 1.0F) {
    m_contentNode->setScale(1.0F);
    return;
  }
  // The morph source in this surface: the compositor's mapping when known, else the sheet corner next to the island.
  std::array<float, 4> island{
      static_cast<float>(sheet[0] + sheet[2]) - m_morphSourceRect[2],
      m_morphFromBottomBar ? static_cast<float>(sheet[1] + sheet[3]) - m_morphSourceRect[3] : static_cast<float>(sheet[1]),
      m_morphSourceRect[2], m_morphSourceRect[3]
  };
  if (m_dsk != nullptr && m_dsk->mappedClip()) {
    const auto& c = *m_dsk->mappedClip();
    island = {static_cast<float>(c[0]), static_cast<float>(c[1]), static_cast<float>(c[2]), static_cast<float>(c[3])};
  }
  const float p = m_morphProgress;
  const float w = std::lerp(island[2], sheetW, p);
  const float h = std::lerp(island[3], sheetH, p);
  const float top = std::lerp(island[1], static_cast<float>(sheet[1]), p);
  const float right = std::lerp(island[0] + island[2], static_cast<float>(sheet[0]) + sheetW, p);
  const float s = std::clamp(std::min(w / sheetW, h / sheetH), 0.2F, 1.0F);
  // Scale about the point that keeps the sheet's top-right corner on the shape's top-right corner.
  const float dx = right - (static_cast<float>(sheet[0]) + sheetW);
  const float dy = top - static_cast<float>(sheet[1]);
  const float k = 1.0F - s;
  const float cornerX = static_cast<float>(sheet[0]) + sheetW - m_contentNode->x();
  const float cornerY = static_cast<float>(sheet[1]) - m_contentNode->y();
  m_contentNode->setTransformOrigin(
      k > 0.001F ? cornerX + dx / k : cornerX, k > 0.001F ? cornerY + dy / k : cornerY
  );
  m_contentNode->setScale(s);
  if (m_surface != nullptr) {
    m_surface->requestRedraw();
  }
}

void PanelManager::settleDetachedMorph() {
  using Property = DskSurfaceClient::Property;
  if (m_dsk == nullptr || closing()) {
    return;
  }
  if (m_contentFit.enabled && m_contentFit.targetHeight > 0 && !m_hop.has_value() && m_contentFit.animation == 0) {
    (void)setCardHeight(m_contentFit.targetHeight);
  }
  restSheetClip();
  m_dsk->set(Property::Opacity, {1.0, 0.0, 0.0, 0.0});
  m_morphSettled = true;
  m_morphExtend = false;
  m_morphClipRunning = false;
  placePanelChrome();
  applyDetachedReveal(m_detachedRevealProgress);
  if (m_surface != nullptr) {
    m_surface->requestRedraw();
  }
}

void PanelManager::bindTrackerOpen(const DskSurfaceClient::Value& islandClip) {
  using Property = DskSurfaceClient::Property;
  const auto tracker = m_gestureTracker.lock();
  if (tracker == nullptr || m_dsk == nullptr || m_activePanel == nullptr || closing()) {
    return;
  }
  const double range = m_gestureRange;
  const DskSurfaceClient::Value sheet = detachedSheetRect();
  for (std::uint32_t i = 0; i < 4; ++i) {
    tracker->bind(*m_dsk, Property::Clip, i, 0.0, range, islandClip[i], sheet[i]);
  }
  tracker->bind(*m_dsk, Property::Radius, 0, 0.0, range, m_morphSourceRadius, panelRadius());
  // Content fades in over the first third of the drag, as the click morph's fast fade.
  tracker->bind(*m_dsk, Property::Opacity, 0, 0.0, range / 3.0, 0.0, 1.0);
  if (m_commitTracker) {
    m_commitTracker();
  }
}

void PanelManager::finishTrackerOpen(bool open) {
  if (m_gestureTracker.expired()) {
    return;
  }
  m_gestureTracker.reset();
  m_commitTracker = nullptr;
  if (open) {
    settleDetachedMorph();
  } else {
    destroyPanel();
  }
}

bool PanelManager::startDetachedMorphClose() {
  using Property = DskSurfaceClient::Property;
  using Curve = DskSurfaceClient::Curve;
  // A sheet that opened with the scale motion closes with it: a return into the source would not mirror its open.
  if (m_dsk == nullptr || m_hop.has_value() || m_scaleFrom.has_value() || !m_dsk->mappedClip() || m_activePanel == nullptr) {
    return false;
  }
  m_closeMotion = CloseMotion::Morph;
  // A settled sheet has no clip: start from its own rect. A clip mid-open retargets from where it is.
  if (m_morphSettled) {
    sendSheetStroke();
    m_dsk->set(Property::Clip, detachedSheetRect());
    m_dsk->set(Property::Radius, {panelRadius(), 0.0, 0.0, 0.0});
  }
  if (m_morphSettled) {
    m_morphProgress = 1.0F;
  }
  m_dsk->animate(Property::Opacity, Curve::SpringClose, {0.0, 0.0, 0.0, 0.0});
  m_dsk->animate(Property::Radius, Curve::SpringClose, {m_morphSourceRadius, 0.0, 0.0, 0.0});
  m_dsk->animate(
      Property::Clip, Curve::SpringClose, *m_dsk->mappedClip(),
      [end = closeEnd()](DskSurfaceClient::EndReason) { end(); },
      // The content and the end fade follow the compositor's clock (7.1.7): start when its clip spring starts.
      onSheet([this, gen = m_destroy.ticket()](std::uint32_t) {
        if (m_destroy.current(gen)) {
          driveContentMorph(0.0F, false);
        }
      })
  );
  return true;
}

void PanelManager::startAttachedOpenAnimation() {
  if (!m_attachedOpenAnimationPending || !m_attachedToBar || m_attachedRevealClipNode == nullptr || closing()) {
    return;
  }
  if (m_attachedPanelBarSettledCallback != nullptr
      && m_output != nullptr
      && !m_attachedPanelBarSettledCallback(m_output, m_sourceBarName)) {
    return;
  }

  m_attachedOpenAnimationPending = false;
  if (attachedRevealOnCompositor()) {
    using Property = DskSurfaceClient::Property;
    // The shell draws the open panel once; the bar cuts its shadow at the final shape for the whole reveal.
    applyAttachedReveal(1.0F);
    const double travel = attachedRevealMaxTravel();
    m_dsk->set(Property::Radius, {0.0, 0.0, 0.0, 0.0});
    m_dsk->set(Property::Translate, attachedRevealShift(travel));
    m_dsk->set(Property::Clip, attachedRevealClip(travel));
    m_slideRunning = true;
    if (m_surface != nullptr) {
      m_surface->requestRedraw();
    }
  }
  slideAttached(true);
}

void PanelManager::publishAttachedPanelGeometry(float revealProgress) {
  if (!m_attachedToBar || !m_attachedPanelGeometryCallback || m_output == nullptr || !m_attachedPanelGeometry) {
    return;
  }
  // While its callbacks run, the panel that took the bar over is the parked one.
  if (m_retiring && m_parked != nullptr && sameBar(*this, *m_parked)) {
    return;
  }

  const float progress = std::clamp(revealProgress, 0.0F, 1.0F);
  if (progress <= 0.001F) {
    m_attachedPanelGeometryCallback(m_output, m_sourceBarName, std::nullopt);
    return;
  }

  auto geometry = *m_attachedPanelGeometry;

  // The bar-side concave bulges only enter the visible clip during the last
  // portion of the animation. Until then the silhouette is a sharp-edged rectangle.
  const float originalRadius = geometry.cornerRadius;
  const bool vertical =
      (m_attachedRevealDirection == AttachedRevealDirection::Right
       || m_attachedRevealDirection == AttachedRevealDirection::Left);
  const float panelMainDim = vertical ? geometry.width : geometry.height;
  const float bulgeRevealAmount = std::clamp(originalRadius - panelMainDim * (1.0F - progress), 0.0F, originalRadius);
  const float crossDelta = originalRadius - bulgeRevealAmount;
  geometry.bulgeRadius = bulgeRevealAmount;

  // The away-side convex corners are visible at full radius throughout the animation.
  // Extend the body main-axis dimension toward the bar so it is at least 2*cornerRadius.
  const float minMainDim = 2.0F * originalRadius;

  switch (m_attachedRevealDirection) {
  case AttachedRevealDirection::Down: {
    const float visibleHeight = geometry.height * progress;
    const float effectiveHeight = std::max(visibleHeight, minMainDim);
    const float extension = effectiveHeight - visibleHeight;
    geometry.y -= extension;
    geometry.height = effectiveHeight;
    geometry.x += crossDelta;
    geometry.width -= 2.0F * crossDelta;
    break;
  }
  case AttachedRevealDirection::Up: {
    const float originalHeight = geometry.height;
    const float visibleHeight = originalHeight * progress;
    const float effectiveHeight = std::max(visibleHeight, minMainDim);
    geometry.y += originalHeight - visibleHeight;
    geometry.height = effectiveHeight;
    geometry.x += crossDelta;
    geometry.width -= 2.0F * crossDelta;
    break;
  }
  case AttachedRevealDirection::Right: {
    const float visibleWidth = geometry.width * progress;
    const float effectiveWidth = std::max(visibleWidth, minMainDim);
    const float extension = effectiveWidth - visibleWidth;
    geometry.x -= extension;
    geometry.width = effectiveWidth;
    geometry.y += crossDelta;
    geometry.height -= 2.0F * crossDelta;
    break;
  }
  case AttachedRevealDirection::Left: {
    const float originalWidth = geometry.width;
    const float visibleWidth = originalWidth * progress;
    const float effectiveWidth = std::max(visibleWidth, minMainDim);
    geometry.x += originalWidth - visibleWidth;
    geometry.width = effectiveWidth;
    geometry.y += crossDelta;
    geometry.height -= 2.0F * crossDelta;
    break;
  }
  }

  m_attachedPanelGeometryCallback(m_output, m_sourceBarName, geometry);
}

void PanelManager::applyPanelCompositorBlur(
    int bodyX, int bodyY, int bodyW, int bodyH, int clipX, int clipY, int clipW, int clipH
) {
  // The blur region is compositor surface state, not a scene node. Callers pass the
  // same body and clip rectangles used by the reveal animation so protocol state
  // cannot get ahead of scene rendering.
  if (m_surface == nullptr || m_activePanel == nullptr) {
    return;
  }
  m_bodyGlassInput = {bodyX, bodyY, bodyW, bodyH, clipX, clipY, clipW, clipH};

  if (blurTraceEnabled()) {
    kLog.debug(
        "blur-trace panel-blur-input mode={} progress={:.3F} phase={} surface={}x{} body={}:{}+{}x{} "
        "clip={}:{}+{}x{}",
        m_attachedToBar ? "attached" : "detached",
        m_attachedToBar ? m_attachedRevealProgress : m_detachedRevealProgress, uiPhaseName(currentUiPhase()),
        m_surface->width(), m_surface->height(), bodyX, bodyY, bodyW, bodyH, clipX, clipY, clipW, clipH
    );
  }

  if (bodyW <= 0 || bodyH <= 0 || clipW <= 0 || clipH <= 0) {
    if (blurTraceEnabled()) {
      kLog.debug("blur-trace panel-blur-clear reason=empty-input");
    }
    setBodyGlass(BodyGlass::None);
    return;
  }
  if (piecesActive()) {
    setBodyGlass(BodyGlass::None);
    return;
  }
  // While the compositor clips the sheet (morph, rest, collapse), the clip shape is the glass.
  if (!m_attachedToBar && m_dsk != nullptr && m_dsk->hasGlassProperty() && m_dsk->hasClip()
      && m_detachedRevealProgress >= 1.0F) {
    setBodyGlass(BodyGlass::Clip);
    return;
  }

  const float radius = panelRadius();
  const CornerShapes corners = m_attachedToBar ? attached_panel::cornerShapes(m_attachedBarPosition) : CornerShapes{};
  const Radii radii = Radii{radius, radius, radius, radius};
  // Both reveal paths pass the body, not the larger box used to draw the flares.
  // placePanelChrome expands that box before applying its logical inset. Applying
  // the inset again here shrinks the glass behind the first and last controls.
  const float left = static_cast<float>(bodyX);
  const float top = static_cast<float>(bodyY);
  const float right = static_cast<float>(bodyX + bodyW);
  const float bottom = static_cast<float>(bodyY + bodyH);
  const float x0 = std::max(left, static_cast<float>(clipX));
  const float y0 = std::max(top, static_cast<float>(clipY));
  const float x1 = std::min(right, static_cast<float>(clipX + clipW));
  const float y1 = std::min(bottom, static_cast<float>(clipY + clipH));
  if (x1 <= x0 || y1 <= y0) {
    if (blurTraceEnabled()) {
      kLog.debug("blur-trace panel-blur-clear reason=empty-clipped");
    }
    setBodyGlass(BodyGlass::None);
    return;
  }
  const bool cutL = x0 > left;
  const bool cutT = y0 > top;
  const bool cutR = x1 < right;
  const bool cutB = y1 < bottom;
  GlassCorners glass = glassCorners(corners, radii, std::min(x1 - x0, y1 - y0) * 0.5F, false);
  glass.radii.tl = cutL || cutT ? 0.0F : glass.radii.tl;
  glass.radii.tr = cutR || cutT ? 0.0F : glass.radii.tr;
  glass.radii.br = cutR || cutB ? 0.0F : glass.radii.br;
  glass.radii.bl = cutL || cutB ? 0.0F : glass.radii.bl;
  m_bodyCard = {.rect = {x0, y0, x1 - x0, y1 - y0}, .radius = glass};
  setBodyGlass(BodyGlass::Card);
  sendBodyCard();
}

void PanelManager::reapplyBodyGlass() {
  if (m_bodyGlassInput) {
    const auto& [bx, by, bw, bh, cx, cy, cw, ch] = *m_bodyGlassInput;
    applyPanelCompositorBlur(bx, by, bw, bh, cx, cy, cw, ch);
  }
}

void PanelManager::setBodyGlass(BodyGlass next) {
  if (m_surface == nullptr || next == m_bodyGlass) {
    return;
  }
  switch (m_bodyGlass) {
  case BodyGlass::None:
    break;
  case BodyGlass::Card:
    m_surface->clearGlassCard();
    break;
  case BodyGlass::Clip:
    m_surface->dsk()->set(DskSurfaceClient::Property::Glass, {0.0, 0.0, 0.0, 0.0});
    break;
  }
  if (next == BodyGlass::Clip) {
    m_surface->dsk()->set(DskSurfaceClient::Property::Glass, {1.0, 0.0, 0.0, 0.0});
  }
  m_bodyGlass = next;
}

void PanelManager::sendBodyCard() {
  if (m_surface == nullptr || m_bodyGlass != BodyGlass::Card) {
    return;
  }
  GlassCard card = m_bodyCard;
  card.material = Style::islandGlass();
  card.node = m_sceneRoot.get();
  card.role = sheetRole();
  // A sheet with a clip is not a body card: setSheetElevation casts its shadow.
  card.shadow = true;
  m_surface->setGlassCards({&card, 1});
}

void PanelManager::applyAttachedDecorationStyle() {
  if (!m_attachedToBar || m_activePanel == nullptr) {
    return;
  }
  const float scale = m_activePanel->contentScale();
  const float radius = Style::scaledRadiusXl(scale);

  if (m_bgNode != nullptr) {
    auto* bg = static_cast<Box*>(m_bgNode);
    bg->setFill(
        compositorTint() ? clearColorSpec()
                         : colorSpecFromRole(materialRole(), sheetTintAlpha())
    );
  }

  if (m_panelShadowNode != nullptr && m_config != nullptr) {
    const auto& shadowConfig = m_config->config().shell.shadow;
    m_panelShadowNode->setVisible(ownShadowOn());
    const RoundedRectStyle shadowStyle = ui::surface_shadow::style(
        shadowConfig, m_attachedBackgroundOpacity,
        ui::surface_shadow::Shape{
            .corners = attached_panel::cornerShapes(m_attachedBarPosition),
            .logicalInset = attached_panel::logicalInset(m_attachedBarPosition, radius),
            .radius = Radii{radius, radius, radius, radius},
        }
    );
    m_panelShadowNode->setStyle(shadowStyle);
  }
}

void PanelManager::setAttachedPanelStateCallback(std::function<void(wl_output*, std::string_view, bool)> callback) {
  m_attachedPanelStateCallback = std::move(callback);
}

void PanelManager::onAttachedBarLayerChanged(
    wl_output* output, std::string_view barName, std::string_view layerSetting
) {
  if (!m_attachedToBar || m_output != output || m_layerSurface == nullptr || m_sourceBarName != barName) {
    return;
  }
  const LayerShellLayer layer = attachedPanelLayerFromBarSetting(layerSetting);
  if (layer == m_panelLayer) {
    return;
  }
  m_clickShield.setLayer(layer);
  m_layerSurface->setLayer(layer);
  m_panelLayer = layer;
}

void PanelManager::onConfigReloaded() {
  m_persistentHost.onConfigReloaded();
  if (!isOpen() || m_config == nullptr || m_activePanel == nullptr) {
    return;
  }
  if (m_attachedToBar && m_layerSurface != nullptr) {
    // The reload may have recreated the host bar: it learns again that its panel is open.
    if (m_attachedPanelStateCallback) {
      m_attachedPanelStateCallback(m_output, m_sourceBarName, true);
    }
    if (m_barConfigProvider) {
      if (const auto barConfig = m_barConfigProvider(m_output, m_sourceBarName)) {
        onAttachedBarLayerChanged(m_output, m_sourceBarName, barConfig->layer);
      }
    }
  }
  if (!m_attachedToBar && m_layerSurface != nullptr) {
    const LayerShellLayer panelLayer = floatingLayer();
    if (panelLayer != m_panelLayer) {
      m_clickShield.setLayer(panelLayer);
      m_layerSurface->setLayer(panelLayer);
      m_panelLayer = panelLayer;
    }
  }

  if (m_attachedToBar) {
    applyAttachedReveal(m_attachedRevealProgress);
  } else {
    applyDetachedReveal(m_detachedRevealProgress);
  }
  const float panelBackgroundOpacity =
      m_attachedToBar ? m_attachedBackgroundOpacity : detachedBackgroundOpacity();
  m_activePanel->setPanelCardOpacity(shell::panel_surface::cardOpacity(m_config, panelBackgroundOpacity));
  if (!m_attachedToBar && m_bgNode != nullptr) {
    auto* bg = static_cast<Box*>(m_bgNode);
    bg->setPanelStyle(true);
    bg->setFill(detachedFill());
    bg->setBorder(detachedBorder(panelBackgroundOpacity), shell::panel_surface::borderWidth(m_config));
  }
  if (m_panelShadowNode != nullptr) {
    const auto& shadowConfig = m_config->config().shell.shadow;
    m_panelShadowNode->setVisible(ownShadowOn());
    if (!m_attachedToBar) {
      const float shadowRadius = panelRadius();
      m_panelShadowNode->setStyle(
          ui::surface_shadow::style(
              shadowConfig, panelBackgroundOpacity,
              ui::surface_shadow::Shape{.radius = Radii{shadowRadius, shadowRadius, shadowRadius, shadowRadius}}
          )
      );
    }
  }
  if (m_surface != nullptr) {
    m_surface->requestUpdate();
  }

  // The remaining work only applies to attached panels that keep the bar's glass.
  if (!isAttachedOpen() || m_output == nullptr || !m_activePanel->inheritsBarBackgroundOpacity()) {
    return;
  }

  const float newOpacity = Style::islandGlass().tint;
  if (std::abs(newOpacity - m_attachedBackgroundOpacity) < 0.001F) {
    return;
  }
  m_attachedBackgroundOpacity = newOpacity;
  sendSheetGlass();
  m_activePanel->setPanelCardOpacity(shell::panel_surface::cardOpacity(m_config, m_attachedBackgroundOpacity));

  applyAttachedDecorationStyle();
  if (m_surface != nullptr) {
    m_surface->requestRedraw();
  }
}

void PanelManager::buildScene(std::uint32_t width, std::uint32_t height) {
  uiAssertNotRendering("PanelManager::buildScene");
  if (m_renderContext == nullptr || m_activePanel == nullptr) {
    return;
  }
  Renderer& renderer = m_surface->renderTarget().renderer();
  const bool hasDecoration = m_activePanel->hasDecoration();

  const auto w = static_cast<float>(width);
  const auto h = static_cast<float>(height);
  bool pourAfterLayout = false;
  if (m_modeCard) configureModeCardSlot(width, height);

  if (m_sceneRoot == nullptr) {
    m_sceneRoot = ui::node({});
    showSheetInk();
    m_sceneRoot->setAnimationManager(m_animations.get());
    if (m_modeCard && ensureDsk()) restSheetClip();
    if (m_layerSurface != nullptr && m_renderContext != nullptr) {
      m_selectPopup = std::make_unique<SelectDropdownPopup>(m_platform->wayland(), *m_renderContext);
      if (m_config != nullptr) {
        m_selectPopup->setShadowConfig(m_config->config().shell.shadow);
      }
      m_selectPopup->setParent(m_surface.get(), m_platform->wayland().outputId(m_output));
      m_sceneRoot->setPopupContext(m_selectPopup.get());
    }
    m_sceneRoot->setSize(w, h);

    Node* sceneParent = m_sceneRoot.get();
    if (m_attachedToBar) {
      auto revealClip = ui::node({});
      revealClip->setClipChildren(true);
      m_attachedRevealClipNode = m_sceneRoot->addChild(std::move(revealClip));

      auto revealContent = ui::node({});
      m_attachedRevealContentNode = m_attachedRevealClipNode->addChild(std::move(revealContent));
      sceneParent = m_attachedRevealContentNode;
    } else {
      auto revealClip = ui::node({});
      revealClip->setClipChildren(true);
      m_detachedRevealClipNode = m_sceneRoot->addChild(std::move(revealClip));

      auto revealContent = ui::node({});
      m_detachedRevealContentNode = m_detachedRevealClipNode->addChild(std::move(revealContent));
      sceneParent = m_detachedRevealContentNode;
    }

    if (hasDecoration && m_config != nullptr && ui::surface_shadow::enabled(true, m_config->config().shell.shadow)) {
      auto shadow = ui::box({});
      m_panelShadowNode = static_cast<Box*>(sceneParent->addChild(std::move(shadow)));
      m_panelShadowNode->setZIndex(-1);
      m_panelShadowNode->setVisible(ownShadowOn());
    }

    if (hasDecoration) {
      auto bg = ui::box({});
      constexpr bool panelBorders = true;
      bg->setPanelStyle(panelBorders);
      if (m_attachedToBar) {
        const float radius = Style::scaledRadiusXl(m_activePanel->contentScale());
        bg->clearBorder();
        bg->setCornerShapes(attached_panel::cornerShapes(m_attachedBarPosition));
        bg->setLogicalInset(attached_panel::logicalInset(m_attachedBarPosition, radius));
        bg->setRadii(Radii{radius, radius, radius, radius});
        // Fill (opacity-dependent) is applied via applyAttachedDecorationStyle() below.
      } else {
        const float backgroundOpacity = detachedBackgroundOpacity();
        bg->setFill(detachedFill());
        bg->setRadius(panelRadius());
        if (panelBorders) {
          bg->setBorder(
              detachedBorder(backgroundOpacity),
              shell::panel_surface::borderWidth(m_config)
          );
        }
      }
      m_bgNode = sceneParent->addChild(std::move(bg));
    }

    // Create panel content inside a wrapper node for staggered fade-in
    auto contentWrapper = ui::node({});
    m_contentNode = contentWrapper.get();
    m_activePanel->setAnimationManager(m_animations.get());
    const float panelBackgroundOpacity =
        m_attachedToBar ? m_attachedBackgroundOpacity : detachedBackgroundOpacity();
    m_activePanel->setPanelCardOpacity(shell::panel_surface::cardOpacity(m_config, panelBackgroundOpacity));
    {
      noctalia::profiling::ScopedTimer t(kLog, "panel: create");
      m_activePanel->create();
    }
    {
      noctalia::profiling::ScopedTimer t(kLog, "panel: onOpen");
      m_activePanel->onOpen(m_pendingOpenContext);
    }
    m_pendingOpenContext.clear();
    if (m_activePanel->root() != nullptr) {
      contentWrapper->addChild(m_activePanel->releaseRoot());
    }
    sceneParent->addChild(std::move(contentWrapper));

    bindInputDispatcher();

    if (m_attachedToBar && m_attachedRevealClipNode != nullptr) {
      m_sceneRoot->setOpacity(1.0F);
      applyAttachedReveal(0.0F);
      m_attachedOpenAnimationPending = true;
    } else if (startPiecesOpen()) {
      pourAfterLayout = true;
    } else if (!startDetachedMorph() && !startDetachedScaleOpen()) {
      applyDetachedReveal(1.0F);
      m_sceneRoot->setOpacity(0.0F);
      fadeSceneRoot(true);
    }

    m_surface->setSceneRoot(m_sceneRoot.get());

    // Set initial keyboard focus if the panel requests it
    if (m_activePanel != nullptr) {
      if (auto* focusArea = m_activePanel->initialFocusArea(); focusArea != nullptr) {
        m_inputDispatcher.setFocus(focusArea);
      }
    }
  }

  m_sceneRoot->setSize(w, h);
  if (m_attachedRevealContentNode != nullptr) {
    m_attachedRevealContentNode->setFrameSize(w, h);
  }
  if (m_detachedRevealContentNode != nullptr) {
    m_detachedRevealContentNode->setFrameSize(w, h);
  }

  // Honor the compositor-configured surface size: a filled axis derives its
  // visual size from the configure (surface minus shadow bleed), and a fixed
  // axis the compositor configured smaller than requested lays out at the
  // configured size instead of overflowing the buffer.
  if (!m_attachedToBar && !m_modeCard) {
    const std::int32_t availW = static_cast<std::int32_t>(width) - m_panelInsetX - m_detachedBleedRight;
    const std::int32_t availH = static_cast<std::int32_t>(height) - m_panelInsetY - m_detachedBleedBottom;
    if (availW > 0 && (m_panelFillWidth || m_panelVisualWidth > static_cast<std::uint32_t>(availW))) {
      m_panelVisualWidth = static_cast<std::uint32_t>(availW);
    }
    if (m_contentFit.enabled) {
      // The card fits inside the slot; a smaller configure shrinks the slot instead.
      const std::int32_t slotAvailH =
          static_cast<std::int32_t>(height) - m_contentFit.slotInsetY - m_detachedBleedBottom;
      if (slotAvailH > 0 && m_contentFit.slotHeight > static_cast<std::uint32_t>(slotAvailH)) {
        m_contentFit.slotHeight = static_cast<std::uint32_t>(slotAvailH);
      }
    } else if (availH > 0 && (m_panelFillHeight || m_panelVisualHeight > static_cast<std::uint32_t>(availH))) {
      m_panelVisualHeight = static_cast<std::uint32_t>(availH);
    }
    if (m_surface != nullptr && mayRestoreInputRegion()) {
      m_surface->setInputRegion({InputRect{
          m_panelInsetX, m_panelInsetY, static_cast<int>(m_panelVisualWidth), static_cast<int>(m_panelVisualHeight)
      }});
    }
  }

  if (m_attachedToBar) {
    applyAttachedReveal(m_attachedRevealProgress);
  } else {
    applyDetachedReveal(m_detachedRevealProgress);
  }

  placePanelChrome();
  {
    noctalia::profiling::ScopedTimer tu(kLog, "panel: first update");
    UiPhaseScope updatePhase(UiPhase::Update);
    m_activePanel->update(renderer);
  }
  {
    noctalia::profiling::ScopedTimer tl(kLog, "panel: first layout");
    UiPhaseScope layoutPhase(UiPhase::Layout);
    layoutActivePanel(renderer);
  }
  if (pourAfterLayout) {
    pourPieces(true);
  }
  applyPendingPanelFocus();
  if (m_pointerInside && (m_activePanel == nullptr || !m_activePanel->ignorePointerEvent())) {
    m_inputDispatcher.syncPointerHover();
  }
}

void PanelManager::placePanelChrome() {
  if (m_activePanel == nullptr || m_sceneRoot == nullptr) {
    return;
  }
  const float w = m_sceneRoot->width();
  const float h = m_sceneRoot->height();
  const auto panelX = static_cast<float>(m_panelInsetX);
  const auto panelY = static_cast<float>(m_panelInsetY);
  const float panelW = m_panelVisualWidth > 0 ? static_cast<float>(m_panelVisualWidth) : w;
  const float panelH = m_panelVisualHeight > 0 ? static_cast<float>(m_panelVisualHeight) : h;
  const float attachedRadius = m_attachedToBar ? Style::scaledRadiusXl(m_activePanel->contentScale()) : 0.0F;
  const bool barIsVertical = m_attachedToBar && (m_attachedBarPosition == "left" || m_attachedBarPosition == "right");
  // The bg extends past the body along the bar cross axis for concave-corner notches.
  const float bgX = barIsVertical ? panelX : panelX - attachedRadius;
  const float bgY = barIsVertical ? panelY - attachedRadius : panelY;
  const float bgW = barIsVertical ? panelW : panelW + attachedRadius * 2.0F;
  const float bgH = barIsVertical ? panelH + attachedRadius * 2.0F : panelH;

  if (m_panelShadowNode != nullptr && m_config != nullptr) {
    const auto& shadowConfig = m_config->config().shell.shadow;
    m_panelShadowNode->setVisible(ownShadowOn());
    const auto shadowOff = shadowDirectionOffset(shadowConfig.direction);
    const auto shadowOffsetX = static_cast<float>(shadowOff.x);
    const auto shadowOffsetY = static_cast<float>(shadowOff.y);
    m_panelShadowNode->setPosition(bgX + shadowOffsetX, bgY + shadowOffsetY);
    m_panelShadowNode->setFrameSize(bgW, bgH);
    if (!m_attachedToBar) {
      const float shadowRadius = panelRadius();
      const float panelBackgroundOpacity = detachedBackgroundOpacity();
      m_panelShadowNode->setStyle(
          ui::surface_shadow::style(
              shadowConfig, panelBackgroundOpacity,
              ui::surface_shadow::Shape{.radius = Radii{shadowRadius, shadowRadius, shadowRadius, shadowRadius}}
          )
      );
    }
  }

  if (m_bgNode != nullptr) {
    const auto extendX = m_morphExtend ? static_cast<float>(m_morphMarginX) : 0.0F;
    const auto extendY = m_morphExtend ? static_cast<float>(m_morphMarginY) : 0.0F;
    const auto extendUp = m_morphExtend ? static_cast<float>(m_morphMarginUp) : 0.0F;
    m_bgNode->setPosition(bgX - extendX, bgY - extendUp);
    const float extendBothX = 2.0F * extendX;
    static_cast<Box*>(m_bgNode)->setFrameSize(bgW + extendBothX, bgH + extendY + extendUp);
  }
  // At rest the clip follows the sheet as it resizes (the compositor draws the shadow along it).
  if (m_sheetElevated && m_morphSettled && !m_morphClipRunning && !m_cardClipRunning && !closing() &&
      m_restClip != detachedSheetRect()) {
    restSheetClip();
  }
  // The sheet got another size while the open spring runs.
  if (m_morphClipRunning && m_dsk != nullptr && !closing() && m_morphClipTarget != targetSheetRect()) {
    animateMorphClip(openCurve());
  }

  // Re-apply opacity-dependent styling for bg and shadow.
  // Ensures these stay in sync if the bar config changed.
  if (m_attachedToBar) {
    applyAttachedDecorationStyle();
  }

  const float kPadding = m_activePanel->hasDecoration() && m_activePanel->padsContent() ? m_activePanel->contentScale() * m_activePanel->contentPadding() : 0.0F;
  m_contentWidth = panelW - kPadding * 2.0F;
  // A content-fitted panel lays its content out at the target height once; while the card
  // animates toward it, the content node clips to the card instead of relaying out.
  const bool fitted = m_contentFit.enabled && m_contentFit.targetHeight > 0;
  if (m_modeCard) m_contentWidth = std::max(0.0F, static_cast<float>(m_modeCard->targetWidth) - kPadding * 2.0F);
  const float layoutHeight = m_modeCard ? static_cast<float>(m_modeCard->targetHeight)
                                      : fitted ? static_cast<float>(m_contentFit.targetHeight) : panelH;
  m_contentHeight = std::max(0.0F, layoutHeight - kPadding * 2.0F);
  if (m_contentNode != nullptr) {
    m_contentNode->setClipChildren((m_contentFit.enabled && !m_hop.has_value()) || m_modeCard.has_value());
    // A card that shrinks under a clip is still tall: its content already rests at the top it will have.
    const float below = m_cardClipRunning || m_morphClipRunning
        ? static_cast<float>(targetSheetRect()[1] - detachedSheetRect()[1])
        : 0.0F;
    m_contentNode->setPosition(panelX + kPadding, panelY + kPadding + below);
    const float clipWidth = m_modeCard ? std::max(0.0F, panelW - kPadding * 2.0F) : m_contentWidth;
    m_contentNode->setSize(clipWidth, std::max(0.0F, panelH - kPadding * 2.0F));
    // A fitted card only changes its height, so its sides cut nothing; a mode card changes both.
    const float beside = m_modeCard ? 0.0F : m_sceneRoot->width();
    m_contentNode->setClipOutset(beside, beside, 0.0F);
  }
}

InputRect PanelManager::modeCardRect(std::int32_t width, std::int32_t height) const {
  const auto& mode = *m_modeCard;
  const auto w = std::clamp(width, 1, std::max(1, mode.slot.width));
  const auto h = std::clamp(height, 1, std::max(1, mode.slot.height));
  return {mode.slot.x + static_cast<int>(std::lround((mode.slot.width - w) * mode.anchorX)),
          mode.slot.y + static_cast<int>(std::lround((mode.slot.height - h) * mode.anchorY)), w, h};
}

void PanelManager::applyModeCardRect(InputRect rect) {
  m_modeCard->current = rect;
  m_panelInsetX = rect.x;
  m_panelInsetY = rect.y;
  m_panelVisualWidth = static_cast<std::uint32_t>(rect.width);
  m_panelVisualHeight = static_cast<std::uint32_t>(rect.height);
  if (m_surface != nullptr && mayRestoreInputRegion()) m_surface->setInputRegion({rect});
  if (m_panelOutputInputRect) {
    *m_panelOutputInputRect = {static_cast<int>(m_panelSurfaceOrigin[0]) + rect.x,
                              static_cast<int>(m_panelSurfaceOrigin[1]) + rect.y, rect.width, rect.height};
    if (m_output != nullptr) m_clickShield.setPanelInputRect(m_output, *m_panelOutputInputRect);
  }
  placePanelChrome();
  if (m_dsk != nullptr && !m_morphClipRunning && !closing()) restSheetClip();
  applyDetachedReveal(m_detachedRevealProgress);
  static const bool trace = std::getenv("DESK_SHELF_GEOMETRY") != nullptr;
  if (trace && m_wlSurface != nullptr && m_activePanelId == "shelf") {
    std::fprintf(stderr, "shelf card-frame %u %d %d %d %d\n",
                 wl_proxy_get_id(reinterpret_cast<wl_proxy*>(m_wlSurface)), rect.x, rect.y, rect.width, rect.height);
  }
}

void PanelManager::configureModeCardSlot(std::uint32_t backingWidth, std::uint32_t backingHeight) {
  auto& mode = *m_modeCard;
  const auto availableWidth = std::max(1, static_cast<int>(backingWidth) - mode.bleedLeft - m_detachedBleedRight);
  const auto availableHeight = std::max(1, static_cast<int>(backingHeight) - mode.bleedTop - m_detachedBleedBottom);
  const auto slotWidth = std::min(availableWidth, mode.maxWidth);
  const auto slotHeight = std::min(availableHeight, mode.maxHeight);
  const InputRect slot{mode.bleedLeft + static_cast<int>(std::lround((availableWidth - slotWidth) * mode.anchorX)),
                       mode.bleedTop + static_cast<int>(std::lround((availableHeight - slotHeight) * mode.anchorY)),
                       slotWidth, slotHeight};
  if (mode.slot.x == slot.x && mode.slot.y == slot.y && mode.slot.width == slot.width && mode.slot.height == slot.height) return;
  if (mode.animation != 0) m_animations->cancel(std::exchange(mode.animation, 0));
  mode.slot = slot;
  mode.targetWidth = std::min(mode.preferredWidth, slotWidth);
  mode.targetHeight = std::min(mode.preferredHeight, slotHeight);
  applyModeCardRect(modeCardRect(mode.targetWidth, mode.targetHeight));
}

bool PanelManager::morphModeCard(std::string_view panelId, float width, float height, const std::function<void()>& rebuild) {
  if (!m_modeCard || !isOpenPanel(panelId) || m_lifecycle.closing() ||
      m_dsk == nullptr || m_contentNode == nullptr || m_sceneRoot == nullptr || !rebuild) return false;
  // A quick Expand can land before the dock-to-sheet opening spring settles. End that effect on its
  // existing host rather than letting two springs compete for DSK Clip or falling back to a new layer.
  if (m_morphClipRunning) settleDetachedMorph();
  auto& mode = *m_modeCard;
  const auto from = mode.current;
  mode.preferredWidth = static_cast<int>(width);
  mode.preferredHeight = static_cast<int>(height);
  const auto to = modeCardRect(mode.preferredWidth, mode.preferredHeight);
  // The new path starts at the speed of the running one, measured along the side that changes most.
  float velocity = 0.0F;
  if (mode.animation != 0) {
    const bool wide = std::abs(to.width - from.width) > std::abs(to.height - from.height);
    const auto span = [wide](const InputRect& a, const InputRect& b) {
      return static_cast<float>(wide ? b.width - a.width : b.height - a.height);
    };
    if (const float way = span(from, to); way != 0.0F) {
      velocity = m_animations->velocity(mode.animation) * span(mode.from, mode.to) / way;
    }
    m_animations->cancel(std::exchange(mode.animation, 0));
  }
  mode.from = from;
  mode.to = to;

  // Keep the Wayland layer, keyboard grab, glass and current visible rectangle alive. Only swap page contents.
  m_inputDispatcher.cancelPointerCapture();
  m_inputDispatcher.setFocus(nullptr);
  TooltipManager::instance().forceDestroy();
  auto retired = m_activePanel->root() != nullptr ? m_contentNode->removeChild(m_activePanel->root()) : nullptr;
  rebuild();
  retired.reset();
  if (m_activePanel->root() != nullptr) m_contentNode->addChild(m_activePanel->releaseRoot());
  mode.targetWidth = to.width;
  mode.targetHeight = to.height;
  if (auto* focus = m_activePanel->initialFocusArea()) m_inputDispatcher.setFocus(focus);

  if (!MotionService::instance().enabled()) {
    applyModeCardRect(to);
    requestLayout();
    return true;
  }
  // Lay the new page out once at its final size. The sheet's clip and input advance in the same presented ticks,
  // without new layer-shell configure round trips or a layout at every spring sample.
  applyModeCardRect(from);
  const auto lerp = [](int a, int b, float t) { return static_cast<int>(std::lround(std::lerp(float(a), float(b), t))); };
  mode.animation = m_animations->animateSpatial(0.0F, 1.0F, Style::spring(Tokens::springMove),
      onSheet([this, from, to, lerp](float t) {
        if (!m_modeCard || closing()) return;
        t = std::clamp(t, 0.0F, 1.0F);
        applyModeCardRect({lerp(from.x, to.x, t), lerp(from.y, to.y, t),
                           lerp(from.width, to.width, t), lerp(from.height, to.height, t)});
        requestRedraw();
      }),
      onSheet([this, to] {
        if (!m_modeCard || closing()) return;
        m_modeCard->animation = 0;
        applyModeCardRect(to);
        requestLayout();
      }), m_sceneRoot.get(), velocity, Unit::Progress);
  requestLayout();
  requestFrameTick();
  return true;
}

void PanelManager::layoutActivePanel(Renderer& renderer) {
  m_activePanel->layout(renderer, m_contentWidth, m_contentHeight);
  if (!m_contentFit.enabled) {
    if (m_hop.has_value()) {
      routeSheetHop();
    }
    return;
  }
  const float padding = m_activePanel->hasDecoration() && m_activePanel->padsContent() ? m_activePanel->contentScale() * m_activePanel->contentPadding() : 0.0F;
  const float natural = m_activePanel->measureContentHeight(renderer, m_contentWidth);
  const auto target = std::clamp<std::uint32_t>(
      static_cast<std::uint32_t>(std::ceil(std::max(0.0F, natural) + padding * 2.0F)), 1U,
      std::max(1U, m_contentFit.slotHeight)
  );
  if (m_hop.has_value()) {
    // The shape hides the card's own height change; a page that grows meanwhile does so once the shape has landed.
    const bool kept = m_hop->open && m_hop->measured;
    m_contentFit.targetHeight = kept ? static_cast<std::uint32_t>(std::lround(m_hop->page[3])) : target;
    (void)setCardHeight(m_contentFit.targetHeight);
    placePanelChrome();
  } else if (target != m_contentFit.targetHeight) {
    const bool firstMeasure = m_contentFit.targetHeight == 0;
    const double top = targetSheetRect()[1];
    m_contentFit.targetHeight = target;
    // A running card clip still heads for its old target while the card keeps its tall height: retarget it.
    if (firstMeasure || (m_panelVisualHeight == target && !m_cardClipRunning && !m_morphClipRunning)) {
      // The open reveal already animates the first appearance.
      if (m_contentFit.animation != 0) {
        m_animations->cancel(m_contentFit.animation);
        m_contentFit.animation = 0;
      }
      (void)setCardHeight(target);
    } else if (!morphCardHeight(target, static_cast<float>(top - targetSheetRect()[1]))) {
      m_contentFit.animation = m_animations->drive(
          m_contentFit.animation, static_cast<float>(m_panelVisualHeight), static_cast<float>(target), Style::spring(Tokens::springMove),
          onSheet([this](float height) {
            if (setCardHeight(static_cast<std::uint32_t>(std::lround(height)))) {
              placePanelChrome();
            }
          }),
          onSheet([this] { m_contentFit.animation = 0; }), m_sceneRoot.get(), 0.0F, Unit::Px
      );
    }
    placePanelChrome();
  }
  // Measuring left the content at its natural height; lay it out at the target.
  m_activePanel->layout(renderer, m_contentWidth, m_contentHeight);
  if (m_hop.has_value()) {
    routeSheetHop();
  }
}

bool PanelManager::setCardHeight(std::uint32_t height) {
  height = std::clamp<std::uint32_t>(height, 1U, std::max(1U, m_contentFit.slotHeight));
  if (height == m_panelVisualHeight) {
    return false;
  }
  const std::int32_t offset = cardOffset(height);
  m_panelVisualHeight = height;
  m_panelInsetY = m_contentFit.slotInsetY + offset;

  // Everything outside the scene that describes the panel's body follows the card.
  if (m_surface != nullptr && mayRestoreInputRegion()) {
    m_surface->setInputRegion(
        {InputRect{m_panelInsetX, m_panelInsetY, static_cast<int>(m_panelVisualWidth), static_cast<int>(height)}}
    );
  }
  if (m_panelOutputInputRect.has_value()) {
    m_panelOutputInputRect->y = m_contentFit.slotOutputY + offset;
    m_panelOutputInputRect->height = static_cast<int>(height);
    if (m_output != nullptr) {
      m_clickShield.setPanelInputRect(m_output, *m_panelOutputInputRect);
    }
    if (m_panelResizedCallback) {
      m_panelResizedCallback();
    }
  }
  if (m_contentFit.attachedSlotGeometry.has_value()) {
    auto geometry = *m_contentFit.attachedSlotGeometry;
    geometry.y += static_cast<float>(offset);
    geometry.height -= static_cast<float>(m_contentFit.slotHeight - height);
    m_attachedPanelGeometry = geometry;
  }
  sendCardBand();
  // The reveal functions republish the attached geometry and the compositor blur region.
  if (m_attachedToBar) {
    applyAttachedReveal(m_attachedRevealProgress);
  } else {
    applyDetachedReveal(m_detachedRevealProgress);
  }
  return true;
}

void PanelManager::sendCardBand() {
  if (!m_contentFit.enabled || m_dsk == nullptr || wayland() == nullptr || wayland()->compositor() == nullptr
      || m_sceneRoot == nullptr) {
    return;
  }
  // An attached card keeps no detached bleed; its shadow still reaches below the card.
  const std::int32_t bleedBelow = std::max(
      m_detachedBleedBottom,
      shell::panel_surface::bleed(m_activePanel != nullptr && m_activePanel->hasDecoration(), m_config->config().shell.shadow).down
  );
  const bool slot = m_hop.has_value();
  wl_region* visible = wl_compositor_create_region(wayland()->compositor());
  wl_region_add(
      visible, 0, slot ? 0 : m_panelInsetY - m_contentFit.slotInsetY,
      static_cast<std::int32_t>(std::ceil(m_sceneRoot->width())),
      m_contentFit.slotInsetY + static_cast<std::int32_t>(slot ? m_contentFit.slotHeight : m_panelVisualHeight) + bleedBelow
  );
  (void)m_dsk->setVisibleRegion(visible);
  wl_region_destroy(visible);
}

void PanelManager::applyPendingPanelFocus() {
  if (m_activePanel == nullptr) {
    return;
  }
  if (auto* area = m_activePanel->takePendingFocusArea(); area != nullptr) {
    m_inputDispatcher.setFocus(area);
  }
}

void PanelManager::prepareFrame(bool needsUpdate, bool needsLayout) {
  if (m_renderContext == nullptr || m_surface == nullptr) {
    return;
  }
  // A retiring panel is only drawn: its content and size stay as they were.
  if (m_activePanel == nullptr || m_retiring) {
    return;
  }

  m_renderContext->makeCurrent(m_surface->renderTarget());
  Renderer& renderer = m_surface->renderTarget().renderer();

  const auto width = m_surface->width();
  const auto height = m_surface->height();

  const bool needsSceneBuild = m_sceneRoot == nullptr
      || static_cast<std::uint32_t>(std::round(m_sceneRoot->width())) != width
      || static_cast<std::uint32_t>(std::round(m_sceneRoot->height())) != height;
  if (needsSceneBuild) {
    noctalia::profiling::ScopedTimer t(kLog, "panel: build scene");
    buildScene(width, height);
  }

  if (!needsSceneBuild && needsUpdate) {
    noctalia::profiling::ScopedTimer t(kLog, "panel: update");
    UiPhaseScope updatePhase(UiPhase::Update);
    m_activePanel->update(renderer);
  }
  if (!needsSceneBuild && needsLayout) {
    noctalia::profiling::ScopedTimer t(kLog, "panel: layout");
    UiPhaseScope layoutPhase(UiPhase::Layout);
    if (m_activePanel != nullptr) {
      layoutActivePanel(renderer);
    }
    if (m_pointerInside && (m_activePanel == nullptr || !m_activePanel->ignorePointerEvent())) {
      m_inputDispatcher.syncPointerHover();
    }
  }
  if (!needsSceneBuild && (needsUpdate || needsLayout)) {
    applyPendingPanelFocus();
  }
}

std::vector<std::string> PanelManager::availablePanelIds() const {
  std::vector<std::string> ids;
  ids.reserve(m_panels.size());
  for (const auto& entry : m_panels) {
    ids.push_back(entry.first);
  }
  for (const auto& entry : m_windowPanels) {
    if (!m_panels.contains(entry.first)) {
      ids.push_back(entry.first);
    }
  }
  m_persistentHost.appendPanelIds(ids);
  return ids;
}

void PanelManager::registerIpc(IpcService& ipc) {
  auto parseOpenArgs = [](std::string_view rawArgs, std::string_view command, std::string& panelId,
                          std::string& context) -> std::optional<std::string> {
    const std::string_view args = StringUtils::trimLeftView(rawArgs);
    if (args.empty()) {
      return "error: " + std::string(command) + " requires a panel id\n";
    }

    const auto sep = args.find_first_of(" \t\n\r\f\v");
    if (sep == std::string_view::npos) {
      panelId = std::string(args);
      context.clear();
      return std::nullopt;
    }

    panelId = std::string(args.substr(0, sep));
    // Preserve the context verbatim (only strip the separator's leading
    // whitespace) — trailing whitespace can be significant, e.g. a command.
    context = std::string(StringUtils::trimLeftView(args.substr(sep + 1)));
    if (auto moved = movedPagePanel(panelId, context)) {
      panelId = std::move(*moved);
      context.clear();
    }
    return std::nullopt;
  };

  auto unknownPanelError = [this](std::string_view panelId) -> std::string {
    std::vector<std::string> ids = availablePanelIds();
    std::ranges::sort(ids);

    std::string error = "error: unknown panel \"" + std::string(panelId) + "\"";
    if (!ids.empty()) {
      error += " (available: " + StringUtils::join(ids, ", ") + ")";
    }
    error += '\n';
    return error;
  };

  ipc.bind(
      noctalia::cli::msg::panelToggle,
      [this, &ipc, parseOpenArgs, unknownPanelError](const std::string& args) -> std::string {
        std::string panelId;
        std::string context;
        if (auto error = parseOpenArgs(args, "panel-toggle", panelId, context)) {
          return *error;
        }
        if (!m_panels.contains(panelId) && !m_panelAliases.contains(panelId) && !m_persistentHost.hasPanel(panelId)
            && !m_windowPanels.contains(panelId)) {
          return unknownPanelError(panelId);
        }
        const auto& origin = ipc.invocationContext();
        std::string token = origin ? origin->activationToken : std::string{};
        // Output left unset: openPanel resolves it (focus source, else compositor probe).
        if (context.empty() && token.empty()) {
          togglePanel(panelId);
        } else {
          togglePanel(panelId, PanelOpenRequest{.context = context, .activationToken = std::move(token)});
        }
        return "ok\n";
      }
  );

  ipc.bind(
      noctalia::cli::msg::panelOpen, [this, &ipc, parseOpenArgs, unknownPanelError](const std::string& args) -> std::string {
        std::string panelId;
        std::string context;
        if (auto error = parseOpenArgs(args, "panel-open", panelId, context)) {
          return *error;
        }
        if (!m_panels.contains(panelId) && !m_panelAliases.contains(panelId) && !m_persistentHost.hasPanel(panelId)
            && !m_windowPanels.contains(panelId)) {
          return unknownPanelError(panelId);
        }

        if (isOpen() && !m_lifecycle.closing() && m_activePanelId == panelId) {
          if (!context.empty() && m_activePanel != nullptr) {
            m_activePanel->onOpen(context);
            refresh();
          }
          return "ok\n";
        }

        const auto& origin = ipc.invocationContext();
        // Output left unset: openPanel resolves it (focus source, else compositor probe).
        openPanel(
            panelId,
            PanelOpenRequest{.context = context, .activationToken = origin ? origin->activationToken : std::string{}}
        );
        return "ok\n";
      }
  );

  ipc.bind(noctalia::cli::msg::panelClose, [this, unknownPanelError](const std::string& args) -> std::string {
    const std::string panelId = StringUtils::trim(args);
    if (!panelId.empty() && StringUtils::splitWhitespace(panelId).size() != 1) {
      return "error: panel-close accepts at most one panel id\n";
    }
    if (!panelId.empty() && !m_panels.contains(panelId) && !m_persistentHost.hasPanel(panelId)
        && !m_windowPanels.contains(panelId)) {
      return unknownPanelError(panelId);
    }
    if (const auto window = m_windowPanels.find(panelId); window != m_windowPanels.end()) {
      window->second.close();
      return "ok\n";
    }
    if (panelId.empty()) {
      for (auto& [id, window] : m_windowPanels) {
        window.close();
      }
    }

    if (!panelId.empty() && m_persistentHost.hasPanel(panelId)) {
      m_persistentHost.close(panelId);
      return "ok\n";
    }
    if (panelId.empty() || isOpenPanel(panelId)) {
      closePanel();
    }
    return "ok\n";
  });

  const auto rejectSettingsArgs = [](const std::string& args, std::string_view command) -> std::optional<std::string> {
    if (StringUtils::trim(args).empty()) {
      return std::nullopt;
    }
    return std::format("error: {} accepts no arguments\n", command);
  };

  ipc.bind(noctalia::cli::msg::settingsOpen, [this, &ipc](const std::string& args) -> std::string {
    const auto& origin = ipc.invocationContext();
    openSettingsWindow(
        std::string(StringUtils::trimLeftView(args)), origin && origin->userInput,
        origin ? origin->activationToken : std::string{}
    );
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::settingsOpenWidget, [this, &ipc](const std::string& args) -> std::string {
    const auto parts = noctalia::ipc::splitWords(args);
    std::string barName;
    std::string widgetName;
    if (parts.size() == 2) {
      barName = parts[0];
      widgetName = parts[1];
    } else if (parts.empty()) {
      // Invoked from a bar widget gesture: the widget is the implicit target.
      const auto& context = ipc.invocationContext();
      if (!context.has_value() || context->widgetName.empty()) {
        return "error: settings-open-widget needs <bar-name> <widget-name> unless invoked from a bar widget\n";
      }
      barName = context->barName;
      widgetName = context->widgetName;
    } else {
      return "error: settings-open-widget takes either no arguments or <bar-name> <widget-name>\n";
    }

    if (!m_openWidgetSettings) {
      return "error: settings window unavailable\n";
    }
    if (isOpen()) {
      closePanel();
    }
    m_openWidgetSettings(std::move(barName), std::move(widgetName));
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::settingsOpenPlugin, [this](const std::string& args) -> std::string {
    const auto parts = noctalia::ipc::splitWords(args);
    if (parts.size() != 1) {
      return "error: settings-open-plugin takes <plugin-id> (e.g. noctalia/notes)\n";
    }
    const std::string& pluginId = parts[0];
    if (!scripting::isValidPluginId(pluginId)) {
      return std::format("error: \"{}\" is not a plugin id (expected author/plugin)\n", pluginId);
    }

    if (!m_openPluginSettings) {
      return "error: settings window unavailable\n";
    }
    if (!openPluginSettings(pluginId)) {
      return std::format("error: plugin \"{}\" is not enabled or has no settings\n", pluginId);
    }
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::settingsClose, [this, rejectSettingsArgs](const std::string& args) -> std::string {
    if (auto error = rejectSettingsArgs(args, "settings-close")) {
      return *error;
    }
    closeSettingsWindow();
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::settingsToggle, [this, &ipc](const std::string& args) -> std::string {
    const auto& origin = ipc.invocationContext();
    toggleSettingsWindow(
        std::string(StringUtils::trimLeftView(args)), origin ? origin->output : nullptr, origin && origin->userInput,
        origin ? origin->activationToken : std::string{}
    );
    return "ok\n";
  });
}

void PanelManager::openPanelMenu(std::vector<ContextMenuControlEntry> entries, const Node& anchor, float width,
                                 std::function<void(std::int32_t)> onActivate) {
  if (m_surface == nullptr || m_renderContext == nullptr || wayland() == nullptr) {
    return;
  }
  const auto parent = popupParentContextForSurface(m_surface.get());
  if (!parent.has_value()) {
    return;
  }
  if (m_panelMenu == nullptr) {
    m_panelMenu = std::make_unique<ContextMenuPopup>(*wayland(), *m_renderContext);
  }
  configureContextMenuPopup(*m_panelMenu);
  m_panelMenu->setOnActivate([onActivate = std::move(onActivate)](const ContextMenuControlEntry& entry) {
    if (entry.id >= 0) {
      onActivate(entry.id);
    }
  });
  Surface* const parentSurface = parent->surface;
  beginAttachedPopup(parentSurface);
  m_panelMenu->setOnDismissed([this, parentSurface] {
    clearActivePopup();
    endAttachedPopup(parentSurface);
  });
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(&anchor, x, y);
  const float scale = m_activePanel != nullptr ? m_activePanel->contentScale() : 1.0F;
  m_panelMenu->open(ContextMenuPopupRequest{
      .entries = std::move(entries),
      .menuWidth = width,
      .contentScale = scale,
      .anchor = PopupAnchorRect{.x = static_cast<std::int32_t>(std::lround(x)),
                                .y = static_cast<std::int32_t>(std::lround(y)),
                                .width = std::max(1, static_cast<std::int32_t>(std::lround(anchor.width()))),
                                .height = std::max(1, static_cast<std::int32_t>(std::lround(anchor.height())))},
      .parent = PopupParent{.surface = parent->surface, .output = parent->output},
      .pointerParentSurface = parent->surface,
      .placement = ContextMenuPopupPlacement{.anchor = PopupAnchor::BottomRight,
                                             .gravity = PopupGravity::BottomLeft,
                                             .offsetY = static_cast<std::int32_t>(std::lround(Tokens::spaceP8 * scale))},
  });
  if (m_panelMenu->isOpen()) {
    setActivePopup(m_panelMenu.get());
  } else {
    endAttachedPopup(parentSurface);
  }
}
