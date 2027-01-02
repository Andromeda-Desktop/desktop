#pragma once

#include "bar/bar_settings.h"
#include "bar/bar_widget_config.h"
#include "core/timer_manager.h"
#include "dock/dock_settings.h"
#include "ipc/ipc_invocation_context.h"
#include "scripting/plugins_config.h"
#include "shell/bar/bar_instance.h"
#include "shell/bar/bar_services.h"
#include "bar/center_island_space.h"
#include "shell/bar/widget_action_dispatcher.h"
#include "shell/bar/widget_factory.h"
#include "shell/chrome_edges.h"
#include "shell/chrome_leaving.h"
#include "shell/focus/shell_focus.h"
#include "ui/dialogs/layer_popup_host.h"
#include "wayland/surface.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class TaskbarWidget;
struct PanelOpenRequest;

class ConfigService;
class CompositorPlatform;
class FileWatcher;
class HttpClient;
class IdleInhibitor;
class IpcService;
class LockKeysService;
class ModemManagerService;
class MprisService;
class BluetoothService;
class LinkService;
class BrightnessService;
class ClipboardService;
class EasyEffectsService;
class ScreenshotSwitch;
class INetworkService;
class NotificationManager;
class PipeWireService;
class PipeWireSpectrum;
class PowerProfilesService;
class RenderContext;
class SystemMonitorService;
class UPowerService;
class TrayService;
class GammaService;
class WeatherService;
namespace noctalia::theme {
  class ThemeService;
}
namespace scripting {
  class ScriptApiContext;
}
struct DragPoint;
struct PointerEvent;
struct wl_surface;

class Bar : public ShellFocusSurfaces {
public:
  Bar();

  // Keyboard reach: one row per island lane. A bar holding the keyboard stays shown, above fullscreen windows.
  [[nodiscard]] std::vector<Row> focusRows(wl_output* output) override;
  void holdKeyboard(wl_surface* surface, LayerShellKeyboard mode) override;
  // The pointer on any bar, for a dock on the same edge.
  void setPointerCallback(std::function<void(const shell::PointerOnBar&)> callback) {
    m_pointerCallback = std::move(callback);
  }
  // The pointer on the clock, which has a surface of its own and is still a part of the bar.
  void onClockPointer(const shell::PointerOnBar& pointer);
  // A bar laid out again or went.
  void setRowsChangedCallback(std::function<void()> callback) { m_rowsChangedCallback = std::move(callback); }

  bool initialize(const BarServices& services);
  void reload();
  // A Focus bar set: only these bar names show, without changing the config; nullopt: the configured bars.
  void setFocusBars(std::optional<std::vector<std::string>> names);
  void closeAllInstances();
  void show();
  void hide();
  void toggle();
  [[nodiscard]] bool isVisible() const noexcept;
  void onOutputChange();
  void onWorkspaceChanged();
  void scheduleHidingUpdate();
  void onSecondTick();
  // True when any bar widget renders a value that changes every second, so the
  // time source should wake on second boundaries.
  [[nodiscard]] bool wantsSecondTicks() const;
  void refresh();
  // Refreshes only widgets that track toplevel/workspace state (active window, workspaces, taskbar, app menu).
  void refreshWindowState();
  void requestLayout();
  // Mounts the sticky modifier item on every bar while a modifier sticks, updates it, and removes it after.
  void syncStickyModifiers();
  // Hides the center section of the islands bar on `output` while the center island takes its place.
  void setCenterCovered(wl_output* output, bool covered);
  void setClockWidth(wl_output* output, float rest, float drawn);
  // The outputs a fullscreen window fills: the stats there read nothing.
  void setFullscreenOutputs(const std::vector<wl_output*>& outputs);
  // Nobody looks at the desktop: it is locked, or every display is off. The stats read nothing.
  void setUnseen(bool unseen);
  // The numbers of the first bar that has them, "12%|24G|54°"; "none" without any.
  [[nodiscard]] std::string describeStats() const;
  void setCenterIslandHidden(wl_output* output, bool hidden);
  // Nullopt unless this output has a top or bottom islands bar that has been laid out.
  [[nodiscard]] std::optional<CenterIslandSpace> centerIslandSpace(wl_output* output) const;
  // Where this output's notifications show: the trailing corner on the bar's side, past every bar there. Nullopt where the
  // center island itself is in that corner (a full-width bar).
  [[nodiscard]] std::optional<CenterIslandSpace> bannerSpace(wl_output* output) const;
  // What shown bars reserve at the upper, lower and right ends of this output.
  [[nodiscard]] float topReserved(wl_output* output) const { return reservedAt(output, "top"); }
  [[nodiscard]] float bottomReserved(wl_output* output) const { return reservedAt(output, "bottom"); }
  [[nodiscard]] float leftReserved(wl_output* output) const { return reservedAt(output, "left"); }
  [[nodiscard]] float rightReserved(wl_output* output) const { return reservedAt(output, "right"); }
  // IPC: the live places of the first bar that has any, one per line, or "none".
  [[nodiscard]] std::string describeLivePlaces() const;
  // True while bars on this output arrive or leave after a look change.
  [[nodiscard]] bool isTransitioning(wl_output* output) const;
  void setCenterIslandSpaceCallback(std::function<void()> callback) { m_centerIslandSpaceCallback = std::move(callback); }
  void setAutoHideSuppressionCallback(std::function<bool(const BarInstance&)> callback);
  // Re-run auto-hide after a panel closes so unrelated bars are not left visible.
  void updateHiding();
  // A panel closed without the pointer moving (key press, etc.). Hover state is
  // unchanged, so no hover event will re-arm the tooltip for the widget the pointer
  // is still sitting on — do it here. No-op when the pointer is not on a bar.
  void rearmTooltipForHoveredWidget();
  // Grabbed popups often swallow Leave; resync pointerInside from the compositor
  // then re-run auto-hide (tray menus, same pattern as dock context menus).
  void reevaluateAutoHideAfterPopup();
  // Requests a redraw on every bar surface without re-running widget update/layout.
  // Intended for reactive restyling (palette changes) where the scene graph has
  // already been mutated in place and only a repaint is needed.
  void requestRedraw();
  bool onPointerEvent(const PointerEvent& event);
  [[nodiscard]] bool isRunning() const noexcept;
  [[nodiscard]] std::optional<LayerPopupParentContext> popupParentContextForSurface(Surface* surface) const noexcept;
  [[nodiscard]] std::optional<LayerPopupParentContext> preferredPopupParentContext(wl_output* output) const noexcept;
  // Returns the bar surface rects on the given output in output-local logical
  // coordinates. Used by the panel click shield to keep clicks on bar widgets
  // flowing to the bar instead of dismissing the active panel.
  [[nodiscard]] std::vector<InputRect> surfaceRectsForOutput(wl_output* output) const;
  // Returns every bar wl_surface across all outputs. Used as the focus-grab
  // whitelist so bar widgets keep receiving clicks.
  [[nodiscard]] std::vector<wl_surface*> allBarSurfaces() const;
  // Bar surfaces that are visually shown and can anchor a Wayland idle inhibitor.
  [[nodiscard]] std::vector<wl_surface*> caffeineAnchorSurfaces() const;
  void
  setAttachedPanelGeometry(wl_output* output, std::string_view barName, std::optional<AttachedPanelGeometry> geometry);
  [[nodiscard]] bool canAttachPanelToBar(wl_output* output, std::string_view barName) const noexcept;
  [[nodiscard]] std::optional<BarConfig> configForBar(wl_output* output, std::string_view barName) const;
  // Anchors a control-center request on the right island of request.output's bar, like a click on it.
  void fillIslandSource(PanelOpenRequest& request, std::string_view panelId) const;
  void fillLauncherSource(PanelOpenRequest& request) const;
  bool fillPartSource(PanelOpenRequest& request, std::string_view panelId) const;
  void fillLiveSource(PanelOpenRequest& request) const;
  // Highest resting layer-shell layer of any enabled bar on the given output (Top when no bar is present). Hot corners
  // use it to sit on the highest bar's layer so they are always activable; an `auto` bar rests on Top.
  [[nodiscard]] LayerShellLayer highestLayerForOutput(wl_output* output) const noexcept;
  // True when an attached panel may start its reveal animation: non-autohide bars, or autohide
  // bars that have finished sliding into their resting position.
  [[nodiscard]] bool isAttachedPanelBarSettled(wl_output* output, std::string_view barName) const noexcept;
  void revealAutoHideForAttachedPanel(wl_output* output, std::string_view barName);
  // An `auto` bar goes to Overlay while its attached panel is open, and back to Top once its own motion settles.
  void setAttachedPanelOpen(wl_output* output, std::string_view barName, bool open);
  void beginAttachedPopup(Surface* surface);
  void endAttachedPopup(Surface* surface);

  void registerIpc(IpcService& ipc);

private:
  [[nodiscard]] float reservedAt(wl_output* output, std::string_view position) const;
  void applyIpcVisibility(bool visible);
  void syncIdleInhibitorAnchors();
  void setInstanceIpcVisible(BarInstance& instance, bool visible);
  [[nodiscard]] bool instanceEffectivelyVisible(const BarInstance& instance) const noexcept;
  static void tickWidgets(std::vector<std::unique_ptr<Widget>>& widgets, float deltaMs);
  [[nodiscard]] static bool widgetsNeedFrameTick(const std::vector<std::unique_ptr<Widget>>& widgets);
  [[nodiscard]] static bool instanceNeedsFrameTick(const BarInstance& instance);
  [[nodiscard]] static bool widgetsWantSecondTicks(const std::vector<std::unique_ptr<Widget>>& widgets);
  [[nodiscard]] static bool instanceWantsSecondTicks(const BarInstance& instance);
  void syncInstances();
  static void forgetTooltip();
  [[nodiscard]] shell::ChromeTransition::Hooks transitionHooks();
  // Takes the instance out of every lookup and input path, then lets the transition animate it out and destroy it.
  // True when the instance was destroyed at once (no motion, or nothing to animate).
  [[nodiscard]] bool retireInstance(std::unique_ptr<BarInstance> instance);
  void retireAllInstances();
  [[nodiscard]] bool animateRetiringOut(shell::ChromeTransition::Id id, shell::ChromeTransition::Finish finish);
  void beginArrival(BarInstance& instance);
  void createInstance(const WaylandOutput& output, std::size_t barIndex, const BarConfig& barConfig);
  [[nodiscard]] TaskbarWidget* findTaskbarWidget(const IpcInvocationContext& context) const;
  void populateWidgets(BarInstance& instance);
  [[nodiscard]] std::unique_ptr<Widget> makeStickyKeysWidget(const BarInstance& instance) const;
  void attachWidgetsToSections(BarInstance& instance);
  void updateWidgetHoverHighlight(BarInstance& instance, InputArea* hoveredArea);
  void animateWidgetHoverHighlight(BarInstance& instance, Widget& widget, bool hovered);
  void animateAreaPress(BarInstance& instance, InputArea& area, bool pressed);
  void updateAccordionExpansion(BarInstance& instance, InputArea* hoveredArea);
  void beginAccordionAnimation(BarInstance& instance, BarCapsuleRun& run, bool expanded);
  void rebuildInstanceContents(BarInstance& instance, const BarConfig& newConfig);
  void buildScene(BarInstance& instance, std::uint32_t width, std::uint32_t height);
  void prepareFrame(BarInstance& instance, bool needsUpdate, bool needsLayout);
  void updateWidgets(BarInstance& instance, bool fullLayout = true);
  void pauseStats(BarInstance& instance) const;
  void applyBarCompositorBlur(BarInstance& instance) const;
  void syncBarSlideLayerTransform(BarInstance& instance) const;
  // Moves the whole bar to shown or hidden; with reduced motion it fades at its place.
  void revealBar(BarInstance& instance, bool visible, std::function<void()> onSettled);
  // Slides the bar to shown or hidden on a compositor spring; false when the shell moves it.
  bool slideOnCompositor(BarInstance& instance, bool visible, std::function<void()> onSettled);
  void syncBarAutoHideInputRegion(BarInstance& instance) const;
  void syncSheetTracker(BarInstance& instance);
  void openSheetFromTracker(BarInstance& instance);
  void finishSheetTracker(BarInstance& instance, double position);
  void syncBarExclusiveZone(BarInstance& instance);
  void syncBarSurfaceChrome(BarInstance& instance);
  // After a layout: names its controls for assistive technology and tells the keyboard focus.
  void syncFocusRows(BarInstance& instance);
  void clearInstancePointerState(BarInstance& instance);
  [[nodiscard]] bool instanceAcceptsPointerInput(const BarInstance& instance) const noexcept;
  [[nodiscard]] bool shouldReserveExclusiveZone(const BarInstance& instance) const noexcept;
  [[nodiscard]] bool barContentVisuallyShown(const BarInstance& instance) const noexcept;
  void revealAutoHideBar(BarInstance& instance);
  // Shown and at rest: a compositor slide still running, hide or reveal, makes it not settled.
  [[nodiscard]] static bool barSettledShown(const BarInstance& instance) noexcept;
  // `auto` rests on Top; other values name the layer.
  [[nodiscard]] static LayerShellLayer restingBarLayer(const BarConfig& config);
  [[nodiscard]] static LayerShellLayer effectiveBarLayer(const BarInstance& instance);
  // A hide or reveal starts: a pending drop to Top waits for it.
  static void autoLayerMotionStarted(BarInstance& instance);
  // A hide or reveal settled: a demoting bar drops to Top after its next frame.
  void finishAutoLayerTransition(BarInstance& instance);
  void applyPendingWorkspaceReveal();
  void startPeekEnd();
  // Decides what of the bar shows (util/chrome_hiding.h) and slides each piece that changed.
  void updateHiding(BarInstance& instance);
  void dragOver(BarInstance& instance, const DragPoint* at);
  void placeHidingPieces(BarInstance& instance);
  void readCoveredPieces(BarInstance& instance);
  [[nodiscard]] bool pieceHeld(const BarInstance& instance, std::size_t piece) const;
  // A pointer that left the bar can be on its clock already, so the bar decides after the events that came with this one.
  void scheduleHiding();
  [[nodiscard]] bool pointerOnClock(const BarInstance& instance) const;
  [[nodiscard]] bool pieceWanted(const BarInstance& instance, std::size_t piece) const;
  static void syncShownFromPieces(BarInstance& instance);
  void islandsSettled(BarInstance& instance);
  // A point on the bar in the scene that its islands are laid out in at rest: while one slides in, what will stand under
  // the pointer already takes it.
  [[nodiscard]] static std::pair<float, float> pointAtRest(const BarInstance& instance, float x, float y);
  [[nodiscard]] std::vector<InputRect> hidingInputRegion(const BarInstance& instance, int surfW, int surfH) const;
  void startHideFadeOut(BarInstance& instance);
  void applyBackgroundPalette(BarInstance& instance);
  // Has the compositor measure the backdrop under a bar whose ink follows it.
  void syncBackdropProbe(BarInstance& instance);
  void syncFrost(BarInstance& instance);
  void showVeil(BarInstance& instance, float veil);
  // Turns liquid glass on for an islands bar; true when the compositor runs it.
  bool syncIslandLiquid(BarInstance& instance);
  // Islands as dsk shapes (v10): clip and radius from the island boxes, material from the glass slider. False when
  // the compositor has no shapes; the blur region path runs then.
  bool syncIslandShapes(BarInstance& instance, bool material) const;
  void syncContentRegion(BarInstance& instance) const;
  [[nodiscard]] std::string showBarIpc(std::string_view args);
  [[nodiscard]] std::string hideBarIpc(std::string_view args);
  [[nodiscard]] std::string toggleBarIpc(std::string_view args);
  [[nodiscard]] std::string setBarHideIpc(std::string_view args);
  [[nodiscard]] std::string setBarLayerIpc(std::string_view args);
  [[nodiscard]] std::optional<std::string> collectBarIpcInstances(
      std::optional<std::string> barName, std::optional<std::string> monitorSelector,
      std::vector<BarInstance*>& instancesOut
  );
  [[nodiscard]] BarInstance* instanceForSurface(Surface* surface) const noexcept;
  [[nodiscard]] BarInstance* instanceForOutput(wl_output* output) const noexcept;
  [[nodiscard]] BarInstance* instanceForBar(wl_output* output, std::string_view barName) const noexcept;

  CompositorPlatform* m_platform = nullptr;
  ConfigService* m_config = nullptr;
  std::optional<std::vector<std::string>> m_focusBars;
  [[nodiscard]] BarConfig resolveBar(const BarConfig& base, const WaylandOutput& output) const;
  NotificationManager* m_notifications = nullptr;
  TrayService* m_tray = nullptr;
  PipeWireService* m_audio = nullptr;
  EasyEffectsService* m_easyEffects = nullptr;
  UPowerService* m_upower = nullptr;
  SystemMonitorService* m_sysmon = nullptr;
  std::vector<wl_output*> m_fullscreenOutputs;
  bool m_unseen = false;
  PowerProfilesService* m_powerProfiles = nullptr;
  INetworkService* m_network = nullptr;
  ModemManagerService* m_modem = nullptr;
  IdleInhibitor* m_idleInhibitor = nullptr;
  MprisService* m_mpris = nullptr;
  PipeWireSpectrum* m_audioSpectrum = nullptr;
  HttpClient* m_httpClient = nullptr;
  WeatherService* m_weatherService = nullptr;
  RenderContext* m_renderContext = nullptr;
  GammaService* m_nightLight = nullptr;
  noctalia::theme::ThemeService* m_themeService = nullptr;
  BluetoothService* m_bluetooth = nullptr;
  LinkService* m_link = nullptr;
  BrightnessService* m_brightness = nullptr;
  LockKeysService* m_lockKeys = nullptr;
  ClipboardService* m_clipboard = nullptr;
  ScreenshotSwitch* m_screenshots = nullptr;
  FileWatcher* m_fileWatcher = nullptr;
  scripting::ScriptApiContext* m_scriptApi = nullptr;
  // Every widget factory, the first and each one a reload builds, gets all of these.
  std::optional<BarServices> m_services;
  std::unique_ptr<WidgetFactory> m_widgetFactory;
  std::vector<std::unique_ptr<BarInstance>> m_instances;
  // Bars a reload replaced while they animate out; never searched by lookups. m_transition is declared after the list
  // it destroys from.
  shell::ChromeLeaving<BarInstance> m_retiring;
  shell::ChromeTransition m_transition;
  // A reload is recreating bars: the instances created meanwhile arrive with motion.
  bool m_arrivalsEnabled = false;
  std::unordered_set<wl_output*> m_centerIslandHiddenOutputs;
  std::function<void()> m_centerIslandSpaceCallback;
  std::function<void()> m_rowsChangedCallback;
  std::function<void(const shell::PointerOnBar&)> m_pointerCallback;
  void tellPointer(const BarInstance& instance, shell::BarPointer event) const;
  void notifyCenterIslandSpace(BarInstance& instance);
  // Wall-clock minute of the last full second-tick update, so minute-changing
  // widgets refresh on the first tick of a new minute even when it lands off
  // the :00 boundary (after suspend, a clock step, or the lock screen).
  std::chrono::sys_time<std::chrono::minutes> m_lastTickMinute;

  // What the instances were built from: reload() keeps the surfaces that still fit.
  std::vector<BarConfig> m_lastBars;
  ShadowStyle m_lastShadow;

  // Surface → BarInstance mapping for pointer event routing
  std::unordered_map<Surface*, BarInstance*> m_surfaceMap;
  BarInstance* m_hoveredInstance = nullptr;
  std::function<bool(const BarInstance&)> m_autoHideSuppressionCallback;
  noctalia::bar::WidgetActionDispatcher m_actionDispatcher;
  Timer m_workspaceRevealDebounce;
  Timer m_workspacePeekHideTimer;
  std::unordered_map<std::uint32_t, std::string> m_lastActiveWorkspaceByOutput;
  bool m_hidingUpdateQueued = false;
  bool m_hidingQueued = false;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
