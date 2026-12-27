#pragma once
#include "config/change.h"
#include "config/value_parse.h"
#include "core/activation_context.h"
#include "protocols/action_trail.h"
#include "protocols/latest_request.h"
#include "core/animation.h"
#include "core/application_scope.h"
#include "core/dirty.h"
#include "core/screencast_consent.h"
#include "core/session_activity.h"
#include "layer/layer_shell_permissions.h"
#include "input/keyboard_layout.h"
#include "input/lid_state.h"
#include "input/modifier_tap.h"
#include "input/shortcuts_inhibit.h"
#include "input/surface_layouts.h"
#include "output/auto_rotate.h"
#include "output/connector_hdr_state.h"
#include "output/enable_overrides.h"
#include "scene/border_rect.h"
#include "scene/effect_registry.h"
#include "scene/effect_selection.h"
#include "scene/surface_shadow.h"
#include "server/focus.h"
#include "output/display_layouts.h"
#include "server/hang_watch.h"
#include "server/output_manager_apply.h"
#include "server/sleep_watch.h"
#include "server/xdg_session_state.h"
#include "util/tracked.h"
#include "view/first_map_launch_receipt.h"
#include "view/presence.h"
#include "view/registry.h"
#include "view/window_motion.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>
#include <wayland-server-core.h>

struct wlr_allocator;
struct wlr_backend;
struct wlr_box;
struct wlr_compositor;
struct wlr_content_type_manager_v1;
struct wlr_image_description_v1_data;
struct wlr_ext_foreign_toplevel_handle_v1;
struct wlr_ext_foreign_toplevel_list_v1;
struct wlr_ext_foreign_toplevel_image_capture_source_manager_v1;
struct wlr_export_dmabuf_manager_v1;
struct wlr_ext_image_copy_capture_session_v1;
struct wlr_ext_image_capture_source_v1;
struct wlr_foreign_toplevel_manager_v1;
struct wlr_idle_inhibit_manager_v1;
struct wlr_idle_notifier_v1;
struct wlr_input_device;
struct wlr_keyboard;
struct wlr_keyboard_shortcuts_inhibit_manager_v1;
struct wlr_keyboard_shortcuts_inhibitor_v1;
struct wlr_layer_shell_v1;
struct wlr_output;
struct wlr_output_layout;
struct wlr_pointer_constraints_v1;
struct wlr_pointer_gestures_v1;
struct wlr_relative_pointer_manager_v1;
struct wlr_renderer;
struct wlr_scene;
struct wlr_scene_buffer;
struct wlr_scene_blur;
struct wlr_scene_output_layout;
struct wlr_scene_rect;
struct wlr_scene_tree;
struct wlr_security_context_manager_v1;
struct wlr_security_context_v1_state;
struct wlr_session;
struct wlr_session_lock_manager_v1;
struct wlr_session_lock_v1;
struct wlr_surface;
struct wlr_tablet;
struct wlr_tablet_manager_v2;
struct wlr_tablet_pad;
struct wlr_tablet_v2_tablet;
struct wlr_tablet_v2_tablet_pad;
struct wlr_tearing_control_manager_v1;
struct wlr_xdg_activation_v1;
struct wlr_xdg_activation_token_v1;
struct wlr_xdg_decoration_manager_v1;
struct wlr_xdg_shell;
struct wlr_xdg_toplevel_tag_manager_v1;
struct wlr_server_decoration_manager;
struct wlr_ext_workspace_group_handle_v1;
struct wlr_ext_workspace_handle_v1;
struct wlr_ext_workspace_manager_v1;
struct wlr_gamma_control_manager_v1;
struct wlr_output_manager_v1;
struct wlr_output_configuration_v1;
struct wlr_scene_tree;
struct wlr_virtual_keyboard_manager_v1;
struct wlr_virtual_pointer_manager_v1;
struct wlr_virtual_pointer_v1;

namespace andromeda {

  enum class InputPermissionKind : uint8_t;

  class EventPacer;
  class ScreenActivityRecorder;
  class MainLoopWorker;
  class SystemKeymapQuery;
  class CpuBoost;
  class LaunchFeedback;
  class SystemdUnits;
  class AppsBus;
  namespace ov {
    class AppIcons;
  }
  namespace qos {
    class Controller;
  }
  enum class ContentType;
  struct ConfigEffects;
  struct LidHoldOutput;
  class OrientationWatch;

  enum class ScreenCastCommandKind : uint8_t {
    Clear,
    SetOutput,
    SetWindow,
    FollowWindow,
    FollowOutput,
    FollowStop,
  };

  struct ScreenCastCommand {
    ScreenCastCommandKind kind = ScreenCastCommandKind::Clear;
    std::string value;
    uint64_t serial = 0;
  };

  // Slow tick that ferries wl_surface.frame callbacks to mapped toplevels that are off the rendered scene but could not
  // be told they are suspended (X11 windows and xdg clients older than version 6). wlroots' scene helper only walks
  // enabled scene nodes, so such a view otherwise never receives another frame_done and a client that gates its
  // game/network loop on the frame callback stalls. A suspended view gets none: clients such as Firefox detect
  // occlusion only from a long callback gap, and a slow tick reads as a slow display that drops video frames. The tick
  // runs only while such a view has a callback pending; its next commit with a callback arms it again.
  inline constexpr int kBackgroundFrameIntervalMs = 100;
  // Longest windows_resize.wait_for_redraw holds a reflow for its clients before it switches without them.
  inline constexpr double kRedrawWaitMs = 150.0;
  // Longest a held close snapshot stays: a safety net well past kRedrawWaitMs, released by the switch before then.
  inline constexpr double kMaxCloseHoldMs = 1000.0;
  inline constexpr std::string_view kLaunchTokenEnvironment = "ANDROMEDA_LAUNCH_TOKEN";

  // The pid of the process owning a surface's Wayland connection, or -1 when the surface has no client or the kernel
  // cannot represent that pid in the compositor's pid namespace.
  [[nodiscard]] pid_t surfaceClientPid(const wlr_surface* surface);

  enum class WheelDirection;
  struct Keybind;
  // Input: the user's own key, wheel, tap or hot corner ran the action. Program: IPC or the compositor itself.
  // SeatPress is the initial key press on a hardware keyboard, not repeats, gestures or virtual devices.
  enum class KeybindSource : uint8_t { Input, Program, SeatPress };

  class AssistKeyboard;
  class AssistPointer;
  class HoverClicker;
  class LargeTextReader;
  class ScreenReader;
  class Magnifier;
  class Cursor;
  class EisInput;
  class InputCapture;
  class BackendManager;
  class FocusManager;
  class Xwayland;
  class ConfigWatcher;
  class DesktopSettingsManager;
  class DesktopOutputManager;
  class CommitTimingManager;
  class DesktopShell;
  class GlobalShortcutService;
  class BackgroundEffectManager;
  class DskSurfaceManager;
  class XdgSessionManager;
  class GreeterChild;
  class FifoManager;
  class AppMenuRegistry;
  class FocusGrabManager;
  class ToplevelThumbnailManager;
  struct InputDeviceInfo;
  class InputMethodRelay;
  class Gestures;
  class ColorManager;
  class SyncobjAcquireBarrier;
  class ShmResidencyBarrier;
  class SyncobjSupersededRelease;
  class SyncobjUnmapRelease;
  class GrowMotion;
  class HintRect;
  class PopupReturn;
  class Keyboard;
  class KeyboardLeds;
  class KeyboardLift;
  class LayerSurface;
  class Output;
  class Overview;
  class Seat;
  class SessionLock;
  class StillCapture;
  class View;
  class Workspace;
  class WorkspaceGroup;
  struct DisplacedWorkspace;
  struct WorkspaceLaunchAnchor;
  class ScratchpadManager;
  class ConfigBanner;
  class ShellNotice;
  class FpsOverlay;
  class ScreenCorners;
  class QuitConfirm;
  class SnapFlyout;
  class TitleBarMotion;
  class SnapAssist;
  class Ipc;
  class Provider;
  class SocketRecovery;

  class Server {
  public:
    static constexpr uint32_t kLayerCount = 4;

    Server();
    ~Server();

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    bool start(const char* startupCmd = nullptr);
    // False when the session failed to start after start() returned (the environment import failed).
    [[nodiscard]] bool run();
    void stop();
    void requestSessionExit();
    [[nodiscard]] bool exitingSession() const { return m_sessionExit != SessionExit::Idle; }
    [[nodiscard]] bool stopping() const { return m_stopping; }

    [[nodiscard]] wl_display* display() const { return m_display; }
    // The one app icon cache.
    ov::AppIcons& appIcons();
    [[nodiscard]] wlr_compositor* compositor() const { return m_compositor; }
    // Null when general.xwayland is off or the Xwayland server could not be created.
    [[nodiscard]] Xwayland* xwayland() const { return m_xwayland.get(); }
    // The keymap compiled from `names`, shared by every keyboard that resolves to the same names: each keyboard device
    // otherwise compiles and keeps its own copy. Returns a new reference the caller unrefs, or null on failure.
    xkb_keymap* compileKeymap(const XkbNames& names);
    [[nodiscard]] EisInput* eisInput() const { return m_eisInput.get(); }
    [[nodiscard]] InputCapture* inputCapture() const { return m_inputCapture.get(); }
    // Null while no accessibility setting needs to see keys.
    [[nodiscard]] AssistKeyboard* assistKeyboard() const { return m_assistKeyboard.get(); }
    // Null while hover to click is off.
    [[nodiscard]] HoverClicker* hoverClicker() const { return m_hoverClicker.get(); }
    [[nodiscard]] LargeTextReader* largeText() const { return m_largeText.get(); }
    [[nodiscard]] ScreenReader* screenReader() const { return m_screenReader.get(); }
    [[nodiscard]] Magnifier& magnifier() const { return *m_magnifier; }
    [[nodiscard]] AssistPointer& assistPointer();
    [[nodiscard]] bool physicalInputDevice(const wlr_input_device* device) const;
    [[nodiscard]] bool keyboardKeyConsumed(wlr_keyboard* keyboard, uint32_t keycode) const;
    [[nodiscard]] wlr_backend* backend() const { return m_backend; }
    [[nodiscard]] wlr_session* session() const { return m_session; }
    [[nodiscard]] wlr_renderer* renderer() const { return m_renderer; }
    [[nodiscard]] wlr_allocator* allocator() const { return m_allocator; }
    [[nodiscard]] wlr_scene* scene() const { return m_scene; }
    [[nodiscard]] ContentType surfaceContentType(wlr_surface* surface) const;
    // The security-context metadata for a restricted client, or null for a
    // client on the ordinary socket.
    [[nodiscard]] const wlr_security_context_v1_state* clientSecurityContext(const wl_client* client) const;
    [[nodiscard]] wlr_export_dmabuf_manager_v1* exportDmabufManager() const { return m_exportDmabufManager; }
    // True while a live cursor session is attached to a capture source of this output.
    [[nodiscard]] bool hasCopyCaptureFor(const wlr_output* output) const;
    // Sends AppsBus `Presenting` when it changes: a non-shell capture session or a mirrored output exists.
    void updatePresenting();
    // The game that fills a screen, or null; null while the session is locked.
    [[nodiscard]] View* fullscreenGame() const;
    // Sends AppsBus `Game` and has the QoS tiers follow when fullscreenGame() changes.
    void updateGame();
    [[nodiscard]] wlr_tearing_control_manager_v1* tearingControlManager() const { return m_tearingControlManager; }
    [[nodiscard]] ColorManager* colorManager() const { return m_colorManager.get(); }
    [[nodiscard]] const wlr_image_description_v1_data* surfaceImageDescription(wlr_surface* surface) const;
    [[nodiscard]] const wlr_image_description_v1_data* surfaceTreeHdrDescription(wlr_surface* surface) const;
    void updateColorPreferences();
    // The blur recipe of appearance.blur; Liquid glass drops the frost's dimming and grain.
    void applyBlurData();
    [[nodiscard]] wlr_scene_tree* xdgTree() const { return m_xdgTree; }
    [[nodiscard]] ScratchpadManager* scratchpadManager() const { return m_scratchpadManager.get(); }
    // Between layer-shell background and bottom: overview wallpaper blur renders
    // before bottom-layer surfaces so they remain sharp.
    [[nodiscard]] wlr_scene_tree* overviewBlurTree() const { return m_overviewBlurTree; }
    // Holds each output's wallpaper blur cache, above the background and bottom layers it caches.
    [[nodiscard]] wlr_scene_tree* blurCacheTree() const { return m_blurCacheTree; }
    [[nodiscard]] wlr_scene_tree* desktopCoverTree() const { return m_desktopCoverTree; }
    [[nodiscard]] wlr_scene_rect* backdrop() const { return m_backdrop; }
    // Between windows and the drag/insert-hint tree: overview cards render here
    // while the real window trees are disabled.
    [[nodiscard]] wlr_scene_tree* overviewTree() const { return m_overviewTree; }
    [[nodiscard]] Overview* overview() const { return m_overview.get(); }
    [[nodiscard]] ConfigBanner* configBanner() const { return m_configBanner.get(); }
    [[nodiscard]] ShellNotice* shellNotice() const { return m_shellNotice.get(); }
    [[nodiscard]] FpsOverlay* fpsOverlay() const { return m_fpsOverlay.get(); }
    [[nodiscard]] QuitConfirm* quitConfirm() const { return m_quitConfirm.get(); }
    [[nodiscard]] SnapFlyout* snapFlyout() const { return m_snapFlyout.get(); }
    [[nodiscard]] SnapAssist* snapAssist() const { return m_snapAssist.get(); }
    // Closes the Snap Layouts flyout and ends snap assist: on lock, workspace switch, overview open, output removal.
    void dismissSnapChrome();
    // Shows the Snap Layouts flyout for `view`: at the window's top centre, or at (x, y) when given (layout coordinates).
    void openSnapLayouts(View& view, bool keyboard, std::optional<std::pair<int, int>> at = std::nullopt);
    // Above xdg windows, below layer-shell top/overlay (drag/drop insert hint).
    [[nodiscard]] wlr_scene_tree* dragTree() const { return m_dragTree; }
    // Parent for wl_data_device drag icons; moved to the cursor while a drag is active.
    [[nodiscard]] wlr_scene_tree* dragIconTree() const { return m_dragIconTree; }
    // Creates the border light layer once the scene exists, or destroys it and unregisters it from the scene.
    void setEffectLightLayer(bool present);
    // Above top panels, below overlay/lock (fullscreen xdg views).
    [[nodiscard]] wlr_scene_tree* fullscreenTree() const { return m_fullscreenTree; }
    [[nodiscard]] wlr_scene_tree* pinnedTree() const { return m_pinnedTree; }
    // Override-redirect X11 windows (menus, tooltips, drag icons), above every window.
    [[nodiscard]] wlr_scene_tree* xwaylandUnmanagedTree() const { return m_xwaylandUnmanagedTree; }
    [[nodiscard]] wlr_scene_tree* imPopupTree() const { return m_imPopupTree; }
    [[nodiscard]] wlr_scene_tree* lockTree() const { return m_lockTree; }
    [[nodiscard]] wlr_scene_tree* heldFrameTree() const { return m_heldFrameTree; }
    // Above the held frame and the lock: the black screen corners (scene/screen_corners.h).
    [[nodiscard]] wlr_scene_tree* screenCornersTree() const { return m_screenCornersTree; }
    // Above everything: the held pictures of a capture still and its overlay (output/screen_freeze.h).
    [[nodiscard]] wlr_scene_tree* stillTree() const { return m_stillTree; }
    [[nodiscard]] StillCapture* stillCapture() const { return m_stillCapture.get(); }
    // Puts the screen corners back above a tree that was just raised to the top.
    void raiseScreenCorners();
    // Brings the screen corners in line with [screen_corners] and the output layout.
    void syncScreenCorners();
    [[nodiscard]] ScreenCorners* screenCorners() const { return m_screenCorners.get(); }
    [[nodiscard]] wlr_scene_tree* shellLayerTree(uint32_t layer) const;
    [[nodiscard]] wlr_output_layout* outputLayout() const { return m_outputLayout; }
    [[nodiscard]] wlr_scene_output_layout* sceneLayout() const { return m_sceneLayout; }
    [[nodiscard]] InputMethodRelay* inputMethodRelay() const { return m_inputMethodRelay.get(); }
    [[nodiscard]] KeyboardLift* keyboardLift() const { return m_keyboardLift.get(); }
    [[nodiscard]] Seat* seat() const { return m_seat.get(); }
    [[nodiscard]] Cursor* cursor() const { return m_cursor.get(); }
    [[nodiscard]] EffectRegistry& effects() { return m_effects; }
    [[nodiscard]] const EffectRegistry& effects() const { return m_effects; }
    [[nodiscard]] EffectSlot& cursorEffectSlot() { return m_cursorEffectSlot; }
    [[nodiscard]] const EffectSlot& cursorEffectSlot() const { return m_cursorEffectSlot; }
    [[nodiscard]] EffectHoldCounts effectHoldCounts(const EffectPool& pool, const EffectSlot* excluded = nullptr) const;
    [[nodiscard]] std::vector<std::string> runtimeEffectSelectors() const;
    [[nodiscard]] std::vector<View*> sortedEffectViews() const;
    void resolveEffectSlot(EffectSlot& slot, EffectKind kind, bool active = true);
    void resolveOutputEffect(Output& output);
    void reconcileEffectSelections();
    [[nodiscard]] EffectSlotActionResult
    applyEffectAction(EffectSlot& slot, EffectKind kind, EffectSlotAction action, std::string_view argument);
    // Nested callbacks can change focus/rules while rendering. Such changes
    // defer effect selection to the owning view's idle callback.
    [[nodiscard]] bool handlingOutputFrame() const { return m_outputFrameDepth != 0; }
    void beginOutputFrame() { ++m_outputFrameDepth; }
    void endOutputFrame() { --m_outputFrameDepth; }

    // Central animation tick: advances every registered owner once per msec and
    // reports whether anything is still animating.
    bool tickAnimations(double nowMsec);
    [[nodiscard]] bool animationsActive() const;
    [[nodiscard]] bool animationsActiveFor(const Output* output) const;
    // No animation is running, no workspace has an arrange waiting for the next frame, and every mapped window has
    // committed its latest configure.
    [[nodiscard]] bool settled() const;
    // Counts configured-state requests: an IPC reply waits for the configured work its request started.
    void noteConfiguredRequest() { ++m_configuredCount; }
    [[nodiscard]] uint64_t configuredRequests() const { return m_configuredCount; }
    [[nodiscard]] bool configuredWorkPending() const;
    [[nodiscard]] const std::optional<OutputMode>& pendingOutputMode() const { return m_pendingOutputMode; }
    // Whole milliseconds on the clock every animation ticks from, for timers and effect time. It follows the monotonic
    // clock unless a test build froze it.
    [[nodiscard]] uint64_t animationClockMsec() const;
    // The animation clock, in fractional milliseconds, at a CLOCK_MONOTONIC instant such as an output's latest vblank.
    // Frames tick from it, so motion steps keep sub-millisecond spacing.
    [[nodiscard]] double animationFrameClockMsec(double monotonicMsec) const;
#ifdef ANDROMEDA_TEST_IPC
    void freezeAnimationClock();
    // Moves a frozen clock forward and schedules a frame on every output. False when the clock is not frozen.
    bool advanceAnimationClock(uint64_t ms);
    // Continues from the frozen time, so animation time never runs backwards.
    void resumeAnimationClock();
    [[nodiscard]] bool animationClockFrozen() const { return m_frozenAnimationClockMsec.has_value(); }
    void emitRendererLostForTest();
    void prepareForSleepForTest(bool sleeping) { onPrepareForSleep(sleeping); }
    // A lid source driven by `lid-test`, as a lid switch would drive one.
    void setLidForTest(LidState state);
    // The lid switch goes away, as an unbound ACPI button driver.
    void removeLidForTest();
    // The lid switch goes away in a libinput suspend, then the session resumes without it.
    void suspendLidForTest();
    void resumeSessionForLidTest() { lidSessionResumed(); }
    // Tablet use and the edge that points up, as the tablet switch and System1's sensor would report them.
    void setTabletForTest(bool tablet);
    void setPanelEdgeForTest(PanelEdgeUp edge);
    [[nodiscard]] bool injectPlaneCursor(std::string_view spec, std::string* error);
    // Presses or releases an evdev key on a seat keyboard, which takes the path of a physical device rather than a
    // virtual keyboard's. The first call attaches that keyboard.
    void injectSeatKeyForTest(uint32_t keycode, bool pressed);
    // A pretend touchscreen, mouse and touchpad, reported and used as physical ones.
    void connectTouchForTest(bool connected);
    void connectMouseForTest(bool connected);
    void connectTouchpadForTest(bool connected);
    // Puts a finger on the pretend touchscreen, 0 to 1 on both axes, or lifts it; without one it is connected first.
    void injectTouchForTest(bool down, double x, double y);
    // A tap at a point of the pretend touchscreen, 0 to 1 on both axes; false without one.
    bool tapForTest(double x, double y);
#endif
    [[nodiscard]] Ipc* ipc() const { return m_ipc.get(); }
    [[nodiscard]] const ScreenCastCommand& screenCastCommand() const { return m_screenCastCommand; }
    void setScreenCastActive(bool active);
    void clearScreenCastTarget();
    bool setScreenCastOutput(const Output& output, std::string* error = nullptr);
    bool setScreenCastWindow(const View& view, std::string* error = nullptr);
    bool followScreenCastWindow(std::string* error = nullptr);
    bool followScreenCastOutput(std::string* error = nullptr);
    void stopFollowingScreenCast();
    void confirmScreenCastDynamic();
    void confirmInputEmulation();
    void confirmInputCapture(bool remember = false);
    void confirmLayerShellAccess(bool remember = false);
    // Forgets a remembered or session answer (`all` for every app) and closes the app's layer surfaces.
    // `done` runs on the event loop once the store answered: false when the app was neither remembered nor allowed
    // this session, or the state write failed.
    void revokeLayerShellAccess(std::string_view app, std::function<void(bool revoked)> done);
    [[nodiscard]] const LayerShellPermissions& layerShellPermissions() const { return *m_layerShellPermissions; }
    // A sandboxed app's last surface awaiting layer-shell access is gone.
    void layerShellRequestGone(const std::string& app);
    void dismissConfirmation();
    // Owners register themselves for the frame tick. The registry is kept in phase order, so the three traversals above
    // never re-state which owners exist or in what order they run.
    void registerAnimatable(Animatable* animatable);
    void unregisterAnimatable(Animatable* animatable);
    [[nodiscard]] HintRect& insertHint();
    void hideInsertHint();
    [[nodiscard]] uint64_t uptimeMs() const;
    [[nodiscard]] SessionLock* sessionLock() const { return m_sessionLock.get(); }
    ConnectorHdrState& connectorHdrState() { return m_connectorHdrState; }
    [[nodiscard]] bool sessionLocked() const { return locked(m_activity); }
    [[nodiscard]] ActivationContext activationContext() const { return {m_activationLockEpoch.ticket().id, !sessionLocked()}; }
    // A lock client was granted the lock and the desktop still shows: key presses belong to nobody.
    [[nodiscard]] bool lockPending() const;
    [[nodiscard]] SessionActivity activity() const { return m_activity; }
    // Proof from a prior lock/sleep/session transition cannot be revived by returning to Active.
    [[nodiscard]] LatestRequest::Ticket sessionActivityTicket() const { return m_sessionActivityEpoch.ticket(); }
    [[nodiscard]] const std::string& activeSubmap() const {
      static const std::string empty;
      return m_activeSubmaps.empty() ? empty : m_activeSubmaps.back();
    }
    // Distinct from activeSubmap(): the stack can hold an entry whose name is
    // empty, and the submap-reset action keys off depth, not the name.
    [[nodiscard]] bool inSubmap() const { return !m_activeSubmaps.empty(); }
    void pushSubmap(const std::string& name);
    void popSubmap();
    [[nodiscard]] wlr_foreign_toplevel_manager_v1* foreignToplevelManager() const { return m_foreignToplevelManager; }
    [[nodiscard]] wlr_ext_foreign_toplevel_list_v1* extForeignToplevelList() const { return m_extForeignToplevelList; }
    [[nodiscard]] wlr_ext_workspace_manager_v1* workspaceManager() const { return m_workspaceManager; }
    [[nodiscard]] wlr_gamma_control_manager_v1* gammaManager() const { return m_gammaManager; }
    [[nodiscard]] wlr_pointer_constraints_v1* pointerConstraints() const { return m_pointerConstraints; }
    [[nodiscard]] wlr_relative_pointer_manager_v1* relativePointerManager() const { return m_relativePointerManager; }
    [[nodiscard]] wlr_pointer_gestures_v1* pointerGestures() const { return m_pointerGestures; }
    [[nodiscard]] wlr_virtual_pointer_manager_v1* virtualPointerManager() const { return m_virtualPointerManager; }
    [[nodiscard]] wlr_tablet_manager_v2* tabletManager() const { return m_tabletManager; }
    [[nodiscard]] Gestures* gestures() const { return m_gestures.get(); }
    [[nodiscard]] bool nested() const { return m_nested; }
    [[nodiscard]] uint32_t modKey() const;
    [[nodiscard]] GlobalShortcutService* globalShortcuts() const { return m_globalShortcutService.get(); }
    // False while another session owns the seat (VT switch).
    [[nodiscard]] bool sessionActive() const;
    // The confirmation panel closed; `globalShortcuts` when it showed a global shortcuts approval.
    void confirmationHidden(bool globalShortcuts);
    [[nodiscard]] std::string_view modKeyName() const;

    // Read-only iteration over the registries. These replace the friend list: callers can walk the registry without
    // reaching into Server's internals or being able to add to and remove from it.
    [[nodiscard]] std::span<const std::unique_ptr<Output>> outputs() const { return m_outputs; }
    [[nodiscard]] std::span<const std::unique_ptr<View>> views() const { return m_registry.all(); }
    [[nodiscard]] ViewRegistry& registry() { return m_registry; }
    [[nodiscard]] std::span<const std::unique_ptr<LayerSurface>> layerSurfaces() const { return m_layerSurfaces; }
    // Puts every status surface back on top of its layer, and every cover above them (LayerSurface::Stacking).
    void raiseStatusSurfaces();
    // Registers a view created for a new toplevel of either shell role.
    View& adoptView(std::unique_ptr<View> view);

    // Runs a parsed action. Shared by the keybind path and the IPC `msg` command.
    bool executeKeybindAction(
        const Keybind& bind, KeybindSource source, std::string* error = nullptr, bool* cooldownBlocked = nullptr
    );
    // The source of the action running now; Program outside executeKeybindAction.
    [[nodiscard]] KeybindSource keybindSource() const { return m_keybindSource; }
    bool cooldownAllows(const Keybind& bind);
    // Re-evaluates alone rules on every workspace whose arrange is still pending.
    void refreshPendingAloneRules();
    // Record that something server-wide became stale. The work happens once, in a fixed order, at the top of the next
    // frame (see Output::flushDirty). Schedules a frame on every output, so recording is always enough.
    void markDirty(Dirty what);
    // Hand the pending set to the flush and clear it.
    [[nodiscard]] Dirty takeDirty() {
      const Dirty pending = m_dirty;
      m_dirty = Dirty::None;
      return pending;
    }
    void relayoutBanner();
    // The shell shows the diagnostics when one is bound; the compositor banner only when none is.
    void showConfigDiagnostics();
    // The config-reload action: reads the settings again, and ends a plain start (config/plain_start.h).
    void reloadUserConfig();
    void relayoutQuitConfirm();
    void spawn(const char* command, const char* description = nullptr, bool withActivationToken = false);
    void completeIpcLaunch(std::string_view tokenName, pid_t pid);
    // The shell named this live token for a user action (dsk_shell_v1 name_token): QoS keeps the app it names thawed,
    // as for an input-backed token.
    void trustActivationToken(std::string_view tokenName);
    void handleConfigReload(const ConfigReloadResult& result);
    // Re-evaluate application idle inhibitors after a surface's presentation
    // visibility changes.
    // `dying` is an inhibitor inside its destroy signal: wlroots unlinks it only after the signal.
    void updateIdleInhibit(const wlr_idle_inhibitor_v1* dying = nullptr);
    // A layer surface mapped: the shell drew its first frame, so libinput may start.
    void layerSurfaceMapped();
    // Re-derive every toplevel's suspended state once the current dispatch settles, so a transition that hides and
    // shows a window within one dispatch never reaches the client.
    void scheduleSuspensionSync();
    // An input of the app QoS tiers changed (docs/qos.md §2).
    void scheduleQos();
    // The user starts to reach hidden apps: frozen apps thaw until every hold ends (docs/qos.md §3).
    void holdQosThawIntent(bool held);
    // True while an overview card or a toplevel capture draws `view`'s content off the shared scene.
    [[nodiscard]] bool viewDrawnOffscreen(const View& view) const;
    // True while a live image-copy session reads `view`'s toplevel capture source.
    [[nodiscard]] bool viewCaptured(const View& view) const;
    // True while a live image-copy session reads `source`.
    [[nodiscard]] bool sourceCaptured(const wlr_ext_image_capture_source_v1* source) const;
    // True while a client waits to read `output`'s next committed buffer: an image-copy session on the output, or a
    // pending screencopy or export-dmabuf frame.
    [[nodiscard]] bool outputCaptureListening(const wlr_output* output) const;
    // A capture waits to take the output's next buffer itself, past the renderer that would read its capture copy.
    [[nodiscard]] bool outputExportPending(const wlr_output* output) const;
    // Lock the next group on one physical keyboard, then synchronize matching
    // named layouts across the remaining keyboards.
    bool cycleKeyboardLayout();
    // Switch to a named layout through a compatible physical keyboard; false when none has it.
    bool setKeyboardLayout(std::string_view layout);
    // Leaves a layout that types no Latin letters, such as Nepali, for one that does while the session is locked: a
    // password typed in the wrong script fails with no hint why. The layout can still be changed on the lock screen.
    void usePasswordLayout();
    // A physical keyboard changed groups through real input. It becomes the
    // canonical source for IPC state and compatible keyboard synchronization.
    void keyboardLayoutChanged(Keyboard* origin);

    // The one way keyboard focus reaches a surface. Toplevels, layer-shell
    // surfaces and the lock screen all route through here so that
    // input.keyboard.track_layout sees every focus change. Bypass delivers the
    // enter through an active keyboard grab instead of letting the grab swallow it.
    enum class KeyboardGrab : uint8_t { Respect, Bypass };
    void notifyKeyboardEnter(wlr_surface* surface, KeyboardGrab grab = KeyboardGrab::Respect);
    void notifyKeyboardClearFocus();
    // Drop every keyboard's consumed-press bookkeeping, for transitions that
    // eat the matching releases.
    void forgetConsumedKeycodes();

    struct KeyboardLayoutState {
      std::vector<std::string> names;
      uint32_t currentIndex = 0;
      xkb_keymap* keymap = nullptr; // the keyboard's own; not referenced
    };
    // The canonical physical keyboard's layout vocabulary and effective group.
    // Nullopt when no configured physical keyboard exists.
    [[nodiscard]] std::optional<KeyboardLayoutState> keyboardLayoutState() const;
    // systemd-localed's keymap, for keyboards whose config sets no XKB names. Empty when unused or unavailable.
    [[nodiscard]] const XkbNames& systemKeymap() const { return m_systemKeymap; }
    void notifyKeyboardLayoutIpc();
    void notifyOverviewChanged();
    void notifySubmapChanged();
    // Coalesced windows-event notification: at most one idle callback per frame
    // regardless of how many window-list-relevant changes happened. A change that crash restore ignores (a title) passes
    // false, so it does not rewrite session.json.
    void scheduleIpcWindowsEvent(bool sessionChanged = true);
    // Same coalescing for the workspace list: layout mode, activation, names and membership all land in one payload,
    // so a switch that renames, reindexes and reactivates emits once.
    void scheduleIpcWorkspacesEvent();
    // Same coalescing for the layer-shell surface list.
    void scheduleIpcLayersEvent();
    // Same coalescing for the output list.
    void scheduleIpcOutputsEvent();

    // Focus lives in FocusManager; these forward so call sites that already
    // hold a Server do not need a second reference.
    void focusView(View* view, FocusReason reason);
    void xwaylandHintsChanged(View* view) { m_focus.xwaylandHintsChanged(view); }
    void restoreActivatedViewKeyboardFocus() { m_focus.restoreActivatedViewKeyboardFocus(); }
    View* viewAt(double lx, double ly, wlr_surface** surface, double* sx, double* sy, LayerSurface** layer = nullptr) {
      return m_focus.viewAt(lx, ly, surface, sx, sy, layer);
    }
    [[nodiscard]] std::optional<SsdFrameHit> ssdFrameAt(double lx, double ly) const {
      return m_focus.ssdFrameAt(lx, ly);
    }
    std::optional<Keybind> handleKeybind(
        uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers, const Keyboard& keyboard
    );
    // The bind this press would fire, without running it. Null when nothing
    // matches (locked sessions match nothing, matching handleKeybind).
    [[nodiscard]] const Keybind* matchKeybind(uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers) const;
    // Combined state across independent keyboard devices. Media and brightness
    // keys commonly come from a device separate from held modifiers. An input
    // method's mirrored keyboard is not independent and is excluded.
    [[nodiscard]] uint32_t keyboardModifiers(bool includeCaptured = false) const;
    [[nodiscard]] bool keyboardShortcutsInhibited() const;
    bool toggleKeyboardShortcutsInhibit();
    // Reconcile existing client inhibitors after a window's rule or the user's override changes.
    void refreshKeyboardShortcutsInhibitors();
    bool handleWheelBind(WheelDirection direction, uint32_t modifiers);
    // Null when no bind matched or its action declined. A throttled bind still
    // returns its chord so the caller can consume the press.
    std::optional<Keybind> handleMouseBind(uint32_t button, uint32_t modifiers, bool* actionExecuted = nullptr);
    // Forks a program the session runs for itself into its own scope under app.slice, where app launches get theirs;
    // it runs without one when the scope cannot be made. As forkChild: the pid, or -1 and errno.
    [[nodiscard]] pid_t
    forkInOwnScope(std::string_view name, const char* description, const std::function<void()>& child);
    // The virtual terminal this key asks for; 0 for any other key.
    [[nodiscard]] static unsigned vtSwitchTarget(uint32_t keysym, uint32_t modifiers);
    bool handleVtSwitch(uint32_t keysym, uint32_t modifiers);
    // The modifier-only bind that a lone tap of this key would run now.
    [[nodiscard]] const Keybind* modifierTapBind(std::span<const uint32_t> keysyms, uint32_t modifiers) const;
    void armModifierTap(const void* source, uint32_t keycode, std::span<const uint32_t> keysyms, uint32_t modifiers);
    [[nodiscard]] std::optional<Keybind> releaseModifierTap(const void* source, uint32_t keycode);
    // The release action of a press bind, ready to run when its key or button comes up.
    [[nodiscard]] std::optional<Keybind> releasePhase(const Keybind& press) const;
    void runReleasePhase(const Keybind& release);
    // Whether `action` confirms the visible confirmation dialog.
    [[nodiscard]] bool confirmsVisibleDialog(KeybindAction action) const;
    void cancelModifierTap() { m_modifierTap.cancel(); }
    // A scroll, touch, pen tip or touchpad gesture: a held modifier key was used, not tapped.
    void otherInputUsed();
    void arrangeLayers(wlr_output* output);
    // Re-send every surface's output scale (views, layer surfaces, popups). Run after anything that changes an output's
    // scale or moves surfaces between outputs outside setWorkspace; the notifies dedup, so extra calls are cheap.
    void refreshSurfaceScales();
    // Re-evaluate each output's policy after keyboard focus or a dynamic window rule changes.
    void refreshOutputPolicies();
    // Syncs every view and layer presence from the settled scene; only the idle that scheduleSuspensionSync adds calls it.
    void syncSuspendedViews();
    [[nodiscard]] Presence layerPresence(const LayerSurface& layer) const;
    // Presence of the mapped view or layer surface that owns surface (root, subsurface or popup); nullopt for none or
    // while a presence sync is pending.
    [[nodiscard]] std::optional<Presence> surfacePresence(wlr_surface* surface) const;
    // Arms the 10 Hz frame-callback tick while a hidden view needs callbacks (see kBackgroundFrameIntervalMs).
    void armBackgroundFrameTimer();
    // Match every output's configured `mirror` to a connected source, starting or stopping mirrors as needed.
    void applyConfiguredMirrors();
    // Start or, with a null source, stop a mirror at runtime; windows on the target move to the source, and the change
    // is saved to displays.toml.
    void setOutputMirror(Output& target, Output* source);
    [[nodiscard]] DesktopOutputManager* desktopOutputManager() const { return m_desktopOutputManager.get(); }
    [[nodiscard]] bool isSessionShell(const wl_client* client);
    // Marks the scene trees of the surfaces dsk_surface_v1 leaves out of captures; `changed` may have lost its mark.
    void syncCaptureExclusion(wlr_surface* changed = nullptr);
    [[nodiscard]] DesktopShell* desktopShell() const { return m_desktopShell.get(); }
    [[nodiscard]] const BackgroundEffectManager* backgroundEffects() const { return m_backgroundEffects.get(); }
    [[nodiscard]] DskSurfaceManager* dskSurfaces() const { return m_dskSurfaces.get(); }
    [[nodiscard]] FifoManager* fifoManager() const { return m_fifoManager.get(); }
    [[nodiscard]] AppMenuRegistry* appMenus() const { return m_appMenus.get(); }
    [[nodiscard]] FocusGrabManager* focusGrabs() const { return m_focusGrabs.get(); }
    [[nodiscard]] DesktopSettingsManager* desktopSettingsManager() const { return m_desktopSettingsManager.get(); }
    // Physical keyboards, mice, touchpads, touchscreens, and tablets; virtual devices are left out.
    [[nodiscard]] std::vector<InputDeviceInfo> inputDevices() const;
    void inputDevicesChanged();
    // input.touch.enabled, and also while a 2-in-1 is folded or no mouse or touchpad is switched on: touch may be the
    // only way to turn it on again.
    [[nodiscard]] bool touchOn() const;
    [[nodiscard]] wlr_output* preferredOutput() const;
    [[nodiscard]] Output* outputFromWlr(wlr_output* output) const;
    // The output whose layout box holds the layout point, or nullptr in a gap between outputs.
    [[nodiscard]] Output* outputAt(double lx, double ly) const;
    [[nodiscard]] Output* outputFromName(const std::string& name) const;
    // Named workspaces on enabled outputs, with native local names taking precedence over displaced ones. A qualifier
    // for an unavailable output identifies a displaced workspace's original output; positions remain output-local.
    [[nodiscard]] std::expected<Workspace*, std::string> resolveNamedWorkspace(
        std::string_view name, WorkspaceGroup* preferred = nullptr, std::string_view output = {}
    ) const;
    // Acquire a temporary destination for an absent workspace, including when a scratchpad return outlives its refuge.
    Workspace* displacedWorkspaceDestination(
        const std::shared_ptr<const DisplacedWorkspace>& home, Output* preferred, Output* excluded = nullptr
    );
    [[nodiscard]] wlr_box usableAreaAt(double lx, double ly, bool floats) const;
    void updateOutputManagerConfig();
    // Change logical desktop membership through the same atomic transaction as
    // wlr-output-management. Unlike DPMS, this displaces and restores views.
    bool setOutputEnabled(Output& output, bool enabled);
    // True while a closed lid holds this built-in panel off the desktop.
    [[nodiscard]] bool lidHoldsOff(const Output& output);
    // The panel is off only because of the hold, so opening the lid brings it back: what Settings shows as lid_hold.
    [[nodiscard]] bool lidHoldShown(const Output& output);
    // What Settings shows as rotation: "" for a display that cannot turn by itself, "ready" for one that would, "on"
    // while it turns with the computer or is locked against it.
    [[nodiscard]] std::string_view rotationStatus(const Output& output) const;
    // Holds the built-in panel at what it shows now, or lets it turn again. False with `error` set when no display
    // turns by itself or the setting cannot be saved.
    bool toggleRotationLock(std::string* error);
    // The published lid state as the hold reads it: open while no lid switch is left.
    [[nodiscard]] bool lidClosedForHold() const;
    // Recompute the mapping for every tablet: focused window, focused output, named output, or full layout. Called at
    // the start of every tablet event so dynamic targets reflect current focus without signal hooks.
    void remapTablets();
    // Maps each touchscreen to its output (input.touch.map_to_output, else its panel), or while that output mirrors
    // another, to the source image it shows. Also called on every touch down, so a reconfigured target applies to the
    // next touch sequence.
    void remapTouches();
    // The tablet-v2 handle for a wlroots tablet, or nullptr when unknown.
    [[nodiscard]] wlr_tablet_v2_tablet* tabletV2FromWlr(const wlr_tablet* tablet) const;

    // Create and destroy headless outputs at runtime, which is how a test drives a monitor being unplugged and coming
    // back. `mode` sizes the new output and paces its frames; without one it starts at 1280x720. Returns the new
    // output's name, or an empty string with `error` set.
    std::string createHeadlessOutput(const std::string& name, std::optional<OutputMode> mode, std::string* error);
    bool destroyOutput(const std::string& name, std::string* error);

    void removeOutput(Output* output);
    // Sends closed to every layer surface on `output`, for an output leaving the desktop for good or to mirror.
    void closeLayerSurfaces(wlr_output* output);
    // With `joinActive`, views join destination's active workspace instead of separate refuge workspaces, so a
    // mirror shows them.
    void reassignOutputViews(Output* source, Output* destination, bool joinActive = false);
    void scheduleDisplacedViewRestore();
    void rememberKeyboardInputSource(Keyboard& keyboard);
    // The keyboard synthetic keys run through; null when the seat has none.
    [[nodiscard]] Keyboard* syntheticKeyboard() const;
    void refreshKeyboardLeds();
    [[nodiscard]] bool syncingKeyboardLocks() const;
    void removeKeyboard(Keyboard* keyboard);
    void removeView(View* view);
    void removeLayerSurface(LayerSurface* layerSurface, wlr_output* output);
    void removeSessionLock(SessionLock* lock);
    void activateSessionLock(SessionLock* lock);
    // Lock file, Locked state and the secure blank over every output.
    void lockBehindBlank();
    // The shell lets a waiting sleep go ahead unlocked (dsk_shell_v1.sleep_ready).
    void sleepReady();
    // A waiting sleep goes ahead once the session is locked and the lock is on screen.
    void readyForSleepIfLocked();
    void darkenForSleep(bool dark);
    void reopenSecondaryCards();
    // An output's configured-state run finished: a sleep may wait for its power-off.
    void noteOutputSettled();
    void unlockSession();
    // Whether the session's phase takes a lock client's unlock: a restart lock or a suspend refuses it.
    [[nodiscard]] bool sessionUnlockAllowed() const {
      return nextActivity(m_activity, SessionEvent::Unlock).has_value();
    }
    void raiseLockTree();
    void updateLockBlank();
    void updateBackdrop();
    // Continuations such as releases and repeats still reset the idle timer, but only a new press or motion may wake
    // outputs that were powered off through a DPMS action.
    void notifyIdleActivity();
    // A deliberate press, touch or scroll also withdraws a pending utility shortcut offer.
    void notifyInputActivity();
    // Pointer, touch and tablet movement wakes outputs but keeps an offer: its reply re-validates the placement.
    void notifyMotionActivity();
    // Input wake applies only when every configured output is powered off. A named DPMS action therefore remains in
    // effect while another configured output is still awake.
    void wakeDpmsOutputs();
    void refocus() { m_focus.refocus(); }
    void refocus(Output* preferred) { m_focus.refocus(preferred); }
    void refocusExplicit(Output* preferred) { m_focus.refocusExplicit(preferred); }
    void reconcileDynamicWorkspaces();
    void clearKeyboardFocus() { m_focus.clearKeyboardFocus(); }
    void layerTakesSeat() { m_focus.layerTakesSeat(); }
    void deactivateViews(View* except = nullptr) { m_focus.deactivateViews(except); }
    [[nodiscard]] LayerSurface* exclusiveKeyboardLayer() const { return m_focus.exclusiveKeyboardLayer(); }
    // Lets a caller other than View's own close animation drive the snapshot with its own duration/curve/style.
    struct CloseSnapshotOverrides {
      int durationMs = 0;
      AnimationCurve curve{.easing = Easing::EaseOutCubic};
      std::string style = "fade";
      double scale = 0.8;
      AnimationEvent event = AnimationEvent::WindowsOut;
      // Show the captured frame unchanged, without any lifecycle, until releaseCloseSnapshot or kMaxCloseHoldMs.
      bool held = false;
    };
    // `content` is the subtree holding the copied buffers (pass `tree` when there is no separate content tree). A
    // positive `box` clips that subtree to the captured content extent. Returns kInvalidCloseSnapshot when the snapshot
    // is dropped.
    [[nodiscard]] CloseSnapshotId animateCloseSnapshot(
        Output* output, wlr_scene_tree* tree, wlr_scene_tree* content, std::vector<BorderSnapshot> borders,
        const wlr_box& box, std::optional<CloseSnapshotOverrides> overrides = std::nullopt, ShadowSnapshot shadow = {},
        int topExtension = 0
    );
    // Place a snapshot's captured box at a canvas origin in output-root coordinates, or hide it while its workspace
    // is not showing.
    void presentCloseSnapshot(CloseSnapshotId id, int canvasX, int canvasY, bool visible);
    // False once the snapshot has been reaped.
    [[nodiscard]] bool closeSnapshotAlive(CloseSnapshotId id) const;
    // Show a snapshot unchanged until releaseCloseSnapshot or kMaxCloseHoldMs; its lifecycle runs from there.
    void holdCloseSnapshot(CloseSnapshotId id);
    // Let a held snapshot go on; one captured held has no lifecycle and is reaped at the end of the current tick.
    void releaseCloseSnapshot(CloseSnapshotId id);
    // Ends a snapshot for an owner whose scene tree goes first. During an animation tick it is hidden, moved off the
    // owner's tree and reaped at the end of that tick; outside one it is freed at once.
    void dropCloseSnapshot(CloseSnapshotId id);
    // The snapshot moves and scales into `box` (layout coordinates) and fades as it arrives, instead of shrinking in
    // place. `speed` is the window's own when it was captured (WindowMotion::speed).
    void setCloseSnapshotTarget(CloseSnapshotId id, const wlr_box& box, const std::array<double, 4>& speed);
    // Takes the snapshot off the screen and returns what it showed; nullopt once it has finished.
    [[nodiscard]] std::optional<WindowMotion> takeCloseSnapshot(CloseSnapshotId id);
    // Keeps the picture of a closed popup until it has faded.
    void showPopupReturn(std::unique_ptr<PopupReturn> picture);
    // Ends the pictures a new popup in `host` at `box` covers; the motion of the last one, for the popup to go on with.
    [[nodiscard]] std::optional<GrowMotion> takePopupReturn(const wlr_scene_tree* host, const wlr_box& box);
    // A box local to a layer surface in layout coordinates; nullopt for an empty box or a surface that is no layer.
    [[nodiscard]] std::optional<wlr_box> layerBoxToLayout(wlr_surface* surface, const wlr_box& box) const;

    // Busy cursor of a pending launch (rulebook §10): ends when the window maps, or after 5 s.
    // Returns the launch icon's box when the launch had icon feedback (rulebook P15: the window grows from it).
    // windowAppId names the window in the launch-time log when the launch had no app id hint.
    std::optional<wlr_box> endLaunchBusy(const std::optional<std::string>& token, std::string_view windowAppId = {});

  private:
    friend class DesktopShell;
    void invalidateUtilityShortcut();
    [[nodiscard]] Workspace* utilityShortcutTarget(View& view) const;
    void presentUtility(View& view, Workspace& target);
    // Takes the assist pointer off the seat once neither mouse keys nor hover to click is on.
    void retireAssistPointer();
    friend class AssistKeyboard;
    friend class AssistPointer;
    friend class EisInput;
    void requestInputEmulation(uint64_t id, std::string_view name);
    void cancelInputEmulation(uint64_t id);
    void requestInputCapture(
        uint64_t id, std::string_view name, uint32_t persistMode, uint32_t capabilities, InputPermissionKind kind
    );
    void cancelInputCapture(uint64_t id);
    void inputCaptureStateChanged(bool active);
    static void onSessionActive(wl_listener* listener, void* data);
    static void onSceneBufferVisibility(wl_listener* listener, void* data);
    static void onSceneInputRegion(wl_listener* listener, void* data);
    // Logout phases, forward only. Handoff: greetd's greeter takes the VT before the shutdown target runs. Requested:
    // systemctl answers on the result pipe. Started: the shutdown target stops the compositor. Each has a deadline,
    // after which the compositor goes on (Handoff) or stops itself.
    enum class SessionExit : uint8_t { Idle, Handoff, Requested, Started };
    static int onSessionExitDeadline(void* data);
    // False when the deadline timer could not be made.
    bool enterSessionExit(SessionExit next);
    void closeSessionExitResult();
    void startSessionShutdown();
    friend class Output;

    bool requestScreenCastCommand(ScreenCastCommandKind kind, std::string value, std::string* error);
    // Moves the share's consent; the pending command lives only while the consent is Asking.
    void applyScreenCastConsent(ScreenCastConsentEvent event);
    void publishScreenCastCommand(ScreenCastCommand command);

    static void
    onProtocolMessage(void* data, wl_protocol_logger_type direction, const wl_protocol_logger_message* message);
    // Every window of `client` answers again.
    void clientResponds(const wl_client* client);
    static void onNewOutput(wl_listener* listener, void* data);
    static void onNewInput(wl_listener* listener, void* data);
    static void onNewXdgToplevel(wl_listener* listener, void* data);
    static void onSetXdgToplevelTag(wl_listener* listener, void* data);
    static void onSetXdgToplevelIcon(wl_listener* listener, void* data);
    static void onSystemBellRing(wl_listener* listener, void* data);
    static void onNewXdgDialog(wl_listener* listener, void* data);
    static void onNewXdgPopup(wl_listener* listener, void* data);
    static void onNewXdgDecoration(wl_listener* listener, void* data);
    static void onNewLegacyDecoration(wl_listener* listener, void* data);
    static void onNewLayerSurface(wl_listener* listener, void* data);
    static void onNewSessionLock(wl_listener* listener, void* data);
    static void onNewPointerConstraint(wl_listener* listener, void* data);
    static void onNewVirtualKeyboard(wl_listener* listener, void* data);
    static void onPendingVirtualKeyboardKeymap(wl_listener* listener, void* data);
    static void onPendingVirtualKeyboardDestroy(wl_listener* listener, void* data);
    static void onNewVirtualPointer(wl_listener* listener, void* data);
    static void onVirtualPointerDestroy(wl_listener* listener, void* data);
    static void onNewIdleInhibitor(wl_listener* listener, void* data);
    static void onIdleInhibitorDestroy(wl_listener* listener, void* data);
    static void onNewShortcutsInhibitor(wl_listener* listener, void* data);
    [[nodiscard]] bool clientShortcutsInhibitAllowed(wlr_surface* surface) const;
    static void onShortcutsInhibitorDestroy(wl_listener* listener, void* data);
    static void onNewImageCopySession(wl_listener* listener, void* data);
    static void onImageCopySessionDestroy(wl_listener* listener, void* data);
    void refreshCaptureRuleEffects(const wlr_ext_image_capture_source_v1* source);
    static void onNewActivationToken(wl_listener* listener, void* data);
    static void onActivationTokenDestroy(wl_listener* listener, void* data);
    static void onRequestActivate(wl_listener* listener, void* data);
    static void onWorkspaceCommit(wl_listener* listener, void* data);
    static void onSetGamma(wl_listener* listener, void* data);
    static void onPointerDestroy(wl_listener* listener, void* data);
    static void onTouchDestroy(wl_listener* listener, void* data);
    static void onTabletDestroy(wl_listener* listener, void* data);
    static void onTabletPadDestroy(wl_listener* listener, void* data);
    static void onTabletPadButton(wl_listener* listener, void* data);
    static void onTabletPadRing(wl_listener* listener, void* data);
    static void onTabletPadStrip(wl_listener* listener, void* data);
    static void onPadKeyboardFocusChange(wl_listener* listener, void* data);
    static void onSwitchDestroy(wl_listener* listener, void* data);
    static void onSwitchToggle(wl_listener* listener, void* data);
    static void onOutputManagerApply(wl_listener* listener, void* data);
    static void onOutputPowerSetMode(wl_listener* listener, void* data);
    static void onOutputManagerTest(wl_listener* listener, void* data);
    static void onOutputLayoutChange(wl_listener* listener, void* data);
    static void onToplevelCaptureRequest(wl_listener* listener, void* data);
    static void onRendererLost(wl_listener* listener, void* data);
    static void onRendererRecoveryIdle(void* data);
    static int onBackgroundFrameTimer(void* data);
    static int onBackgroundRenderTimer(void* data);
    // Arms the background-render tick for the fastest refresh among hidden `background_render` windows, or disarms it
    // when there are none.
    void armBackgroundRenderTimer();
    static int onStartupRulesTimer(void* data);
    static int onTerminateSignal(int signal, void* data);
    void emitIpcWindowsEvent();
    void emitIpcWorkspacesEvent();
    void emitIpcLayersEvent();
    void emitIpcOutputsEvent();
    static void onLayerKeyboardFocusChange(wl_listener* listener, void* data);
    static void onDataControlFocusChange(wl_listener* listener, void* data);
    static void onDisplacedRestoreIdle(void* data);
    static void onSuspensionSyncIdle(void* data);

    void trackActivationToken(wlr_xdg_activation_token_v1* token, bool compositorIssued);
    void assignLaunchOriginFromEnvironment(View& view);
    bool claimLaunchOrigin(View& view, wlr_xdg_activation_token_v1* token);
    // Document broker only. Map ownership comes from server resources; app
    // IDs and opaque token strings alone cannot attest receiver identity.
    enum class DocumentOffer : uint32_t { Rejected = 0, GuardedFresh = 2 };
    DocumentOffer markDocumentOpen(
        std::string_view tokenName, wl_client& issuer, View& source, std::string_view receiverRegistration
    );
    [[nodiscard]] std::vector<Ref<View>> committedDocumentRoots(const View& receiver) const;
    bool bindDocumentOpenPlacement(
        std::string_view tokenName, View& candidate,
        const std::shared_ptr<FirstMapPlacementReply>& reply
    );
    [[nodiscard]] static bool documentOpenTargetCurrent(
        const View* target, const wlr_surface* activationSurface, const wlr_xdg_activation_token_v1& token
    );
    static void observeDocumentOpenPlacement(
        View& target, wlr_surface& activationSurface, wlr_xdg_activation_token_v1& token
    );

    void addOutput(wlr_output* output);
    void addKeyboard(wlr_input_device* device);
    struct PendingVirtualKeyboard {
      Server* server = nullptr;
      wlr_keyboard* keyboard = nullptr;
      wl_listener keymap{};
      wl_listener destroy{};
    };
    static void destroyPendingVirtualKeyboard(PendingVirtualKeyboard* pending);
    void syncKeyboardLayout(Keyboard* source);
    void addPointer(wlr_input_device* device);
    void addTouch(wlr_input_device* device);
    struct TabletDevice {
      Server* server = nullptr;
      wlr_input_device* device = nullptr;
      wlr_tablet_v2_tablet* v2 = nullptr;
      wl_listener destroy{};
    };
    struct TabletPadDevice {
      Server* server = nullptr;
      wlr_input_device* device = nullptr;
      wlr_tablet_v2_tablet_pad* v2 = nullptr;
      // The tablet this pad is paired with for enter/leave delivery; may be null.
      TabletDevice* tablet = nullptr;
      // Surface currently sent pad enter; the paired tablet's focused surface.
      wlr_surface* enteredSurface = nullptr;
      wl_listener destroy{};
      wl_listener button{};
      wl_listener ring{};
      wl_listener strip{};
    };
    void addTablet(wlr_input_device* device);
    void addTabletPad(wlr_input_device* device);
    struct SwitchDevice {
      Server* server = nullptr;
      wlr_input_device* device = nullptr;
      std::optional<LidStateCoordinator::SourceId> lidSource;
      // The tablet mode switch, unset on a device without one.
      std::optional<bool> tabletMode;
      wl_listener destroy{};
      wl_listener toggle{};
    };
    void addSwitch(wlr_input_device* device);
    void scheduleLidStateReconcile();
    void reconcileLidState();
    static void onLidStateReconcileIdle(void* data);
    // Brings every built-in panel to its policy minus the lid hold (output/lid_hold.h), one apply each.
    void scheduleLidHoldReconcile();
    static void onLidHoldReconcileIdle(void* data);
    void reconcileLidHold();
    // A built-in panel that turns with the computer (output/auto_rotate.h). One panel only: with two, nothing says
    // which one the sensor belongs to.
    [[nodiscard]] Output* turningPanel() const;
    [[nodiscard]] bool usedAsTablet() const;
    // nullopt for a display that cannot turn by itself.
    [[nodiscard]] std::optional<AutoRotateState> autoRotateState(const Output& panel) const;
    // Reads usedAsTablet once the input devices settle.
    void scheduleTabletUse();
    static int onTabletUseTimer(void* data);
    void reconcileAutoRotate();
    // The turn that brings a display to its wanted transform; nullopt when every one has it.
    [[nodiscard]] std::optional<OutputTurn> nextTurn() const;
    void adoptOutputTurn(const OutputManagerApply& apply);
    // Tells the screen activity recorder whether any display is lit.
    void syncScreenActivity();
    void lidSourceRemoved(LidStateCoordinator::SourceId source, bool suspended);
    // A libinput suspend keeps the hold; a lid switch that has not come back kLidResumeGraceMs after the session resumes
    // releases it.
    void lidSessionResumed();
    static int onLidResumeTimer(void* data);
    // Every output as the lid hold sees it, in m_outputs order.
    [[nodiscard]] std::vector<LidHoldOutput> lidHoldOutputs();
    void applyTabletConfig(TabletDevice& tablet);
    void applyTabletPadConfig(TabletPadDevice& pad);
    void pairTabletPads();
    // The output holding keyboard focus, or nullptr when focus is not on any
    // output (no surface, or an unmapped workspace).
    [[nodiscard]] Output* focusedOutput() const;
    void updateSeatCapabilities();
    void beginSessionLock(wlr_session_lock_v1* lock);
    void recreateRenderer();
    // GPU submits run off the main thread; ANDROMEDA_RENDER_THREAD=0 keeps them on it.
    void startRenderThread();
    void applyConfig(const ConfigEffects& effects);
    // Recompile every keyboard's keymap from the current config and system keymap.
    void applyKeyboardConfig();
    void applyAssistConfig();
    void startGatedScope(
        const std::string& unit, pid_t pid, int gateWrite, const char* description,
        std::optional<std::uint64_t> cpuWeight, std::chrono::steady_clock::time_point requested
    );
    // Re-read the system keymap on a worker when the config uses it; applies the keyboard config when it changed.
    void refreshSystemKeymapAsync();
    bool adoptSystemKeymap(XkbNames names);
    void clearNormalFocus() { m_focus.clearNormalFocus(); }
    void setLockBlankEnabled(bool enabled);
    void handleWorkspaceCommit(void* data);
    [[nodiscard]] Workspace* workspaceFromHandle(wlr_ext_workspace_handle_v1* handle) const;
    // An enable request builds its heads from live state when it starts, so it keeps what the applies before it set.
    struct QueuedOutputEnable {
      Output* output;
      bool enabled;
      // The lid hold's own enable: it saves nothing and records no session choice.
      bool lid = false;
    };
    // A saved layout for the connected set; its heads are built from live state when it starts.
    struct QueuedOutputLayout {
      std::vector<std::string> names; // sorted: the set it was found for
      std::vector<SavedOutput> outputs;
      std::vector<HeldOutputEnable> heldEnables;
    };
    using QueuedOutputConfig =
        std::variant<wlr_output_configuration_v1*, QueuedOutputEnable, QueuedOutputLayout, OutputTurn>;
    // False when the configuration fails before its draw; the commit and the client's reply follow the draw's kick.
    bool applyOutputManagerConfig(QueuedOutputConfig config, bool testOnly);
    bool runOutputManagerConfig(
        wlr_output_configuration_v1* config, bool testOnly, OutputApplyOrigin origin,
        std::vector<HeldOutputEnable> heldEnables, std::optional<OutputTurn> turn
    );
    // The apply in flight: draws its current step once the GL context is home; false when the states fail to build.
    bool drawOutputApplyStep();
    static void onOutputApplyKick(void* data, bool drawn);
    // Commits the current step's draw and moves to the next step (OutputManagerApply::Step).
    void outputApplyStepDone(bool drawn);
    void continueOutputRestore();
    void finishOutputApply();
    // Sends the result, makes the configuration live when it applied, and frees the apply.
    void completeOutputManagerApply(OutputManagerApply& apply);
    static void onOutputManagerContextHome(void* data, bool ok);
    // Starts the oldest queued apply once the GL context is home. Queued applies wait for the one in flight, or for
    // the context (then an onOutputManagerContextHome kick is armed).
    void startQueuedOutputConfig();
    // Fails the apply in flight and the queued ones: an output they name goes away.
    void abortOutputManagerApply();
    bool buildOutputManagerSceneStates(
        OutputManagerApply::FrameMasks& masks, wlr_output_swapchain_manager& manager, wlr_backend_output_state* pending,
        size_t pendingLen
    );
    bool commitOutputManagerSceneStates(wlr_backend_output_state* pending, size_t pendingLen);
    [[nodiscard]] wlr_output_configuration_v1* outputConfigFrom(const QueuedOutputConfig& config) const;
    [[nodiscard]] static OutputApplyOrigin originOf(const QueuedOutputConfig& config);
    [[nodiscard]] static std::vector<HeldOutputEnable> heldEnablesOf(const QueuedOutputConfig& config);
    [[nodiscard]] static std::optional<OutputTurn> turnOf(const QueuedOutputConfig& config);
    [[nodiscard]] wlr_output_configuration_v1* turnConfig(const OutputTurn& turn) const;
    // The live state of every output, for the layout of the connected set; nullopt when two share a saved name.
    // A panel the lid holds off, or one in heldOff (held when the apply that just committed started, and left off by
    // it), is reported as its policy, so the hold never reaches a saved layout.
    [[nodiscard]] std::optional<std::vector<SavedOutput>>
    liveDisplayLayout(std::span<const Output* const> heldOff = {});
    void scheduleDisplayLayoutRestore();
    static void onDisplayLayoutRestoreIdle(void* data);
    void restoreDisplayLayout();
    [[nodiscard]] bool initialOutputEnabled(const Output& output);
    // On the desktop by config and session choices, ignoring the lid.
    [[nodiscard]] bool policyOutputEnabled(const Output& output);
    void rememberOutputEnableOverride(const Output& output, bool enabled);
    void rememberHeldOutputEnable(const HeldOutputEnable& held);
    void restoreDisplacedViews();
    void refreshDisplacedWorkspace(Workspace& workspace);
    [[nodiscard]] WorkspaceGroup* workspaceGroupFromHandle(wlr_ext_workspace_group_handle_v1* handle) const;

    struct IdleInhibitorWatch {
      Server* server = nullptr;
      wlr_idle_inhibitor_v1* inhibitor = nullptr;
      wl_listener destroy{};
    };
    struct ShortcutsInhibitorWatch {
      Server* server = nullptr;
      wlr_keyboard_shortcuts_inhibitor_v1* inhibitor = nullptr;
      // Preserve the user's manual deactivation while a rule temporarily prevents client inhibition.
      bool requestedActive = true;
      wl_listener destroy{};
    };
    struct ImageCopySessionWatch {
      Server* server = nullptr;
      // Owned by wlroots; freed at the end of session_destroy, after the destroy
      // signal has been emitted. This listener runs during that emission and erases
      // the watch, so the pointer stays valid for every use below.
      wlr_ext_image_copy_capture_session_v1* session = nullptr;
      // Identity only; never dereferenced, so output teardown order cannot dangle.
      wlr_output* output = nullptr;
      wl_listener destroy{};
    };
    struct PointerDevice {
      Server* server = nullptr;
      wlr_input_device* device = nullptr;
      wl_listener destroy{};
    };
    struct TouchDevice {
      Server* server = nullptr;
      wlr_input_device* device = nullptr;
      wl_listener destroy{};
    };
    void applyTouchConfig(TouchDevice& touch);
    void applyTouchConfigs();
    // Many touchscreens also show up as a mouse of their own, which nobody holds.
    [[nodiscard]] bool touchscreensOwn(wlr_input_device* pointer) const;
    [[nodiscard]] bool pointerSwitchedOn(wlr_input_device* pointer) const;
    struct VirtualPointerDevice {
      Server* server = nullptr;
      wlr_virtual_pointer_v1* vpointer = nullptr;
      wl_listener destroy{};
    };
    struct ActivationTokenWatch {
      Server* server = nullptr;
      std::chrono::steady_clock::time_point createdAt;
      ActivationContext context;
      bool compositorIssued = false;
      bool inputBacked = false;
      bool pointerBacked = false;
      bool launchClaimed = false;
      // The app id an input-backed token names: QoS keeps that app thawed while the token lives.
      std::string openTarget;
      bool opensUnknown = false; // input-backed and names no other app: QoS keeps every app thawed while it lives
      pid_t launchPid = 0;
      std::shared_ptr<WorkspaceLaunchAnchor> launchWorkspace;
      using DocumentOrigin = FirstMapLaunchReceipt<View, Workspace, Output>::Origin;
      std::optional<DocumentOrigin> documentOrigin;
      bool documentOpenMarked = false;
      bool documentOpenBound = false;
      Ref<View> documentReceiver;
      std::vector<Ref<View>> documentRoots;
      Ref<Workspace> documentReceiverWorkspace;
      Ref<Output> documentReceiverOutput;
      Ref<View> documentTarget;
      std::weak_ptr<FirstMapPlacementReply> documentReply;

      std::string launchScratchpad;
      std::string tokenName;
      std::string launchOutputName;
      std::string launchWorkspaceId;
      wl_listener destroy{};
    };

    wl_display* m_display = nullptr;
    wl_protocol_logger* m_protocolLogger = nullptr;
    wlr_backend* m_backend = nullptr;
    wlr_session* m_session = nullptr;
    wl_listener m_sessionActive{};
    wl_listener m_sceneBufferVisibility{};
    wl_listener m_sceneInputRegion{};
    wlr_renderer* m_renderer = nullptr;
    wlr_allocator* m_allocator = nullptr;
    wlr_compositor* m_compositor = nullptr;
    wlr_output_layout* m_outputLayout = nullptr;
    wlr_scene* m_scene = nullptr;
    wlr_content_type_manager_v1* m_contentTypeManager = nullptr;
    wlr_ext_data_control_manager_v1* m_extDataControlManager = nullptr;
    wlr_data_control_manager_v1* m_dataControlManager = nullptr;
    wlr_security_context_manager_v1* m_securityContextManager = nullptr;
    EffectRegistry m_effects;
    EffectSelection m_effectSelection;
    EffectSlot m_cursorEffectSlot;
    unsigned m_outputFrameDepth = 0;
    wlr_scene_output_layout* m_sceneLayout = nullptr;
    wlr_xdg_shell* m_xdgShell = nullptr;
    wlr_xdg_toplevel_tag_manager_v1* m_xdgToplevelTagManager = nullptr;
    wlr_xdg_decoration_manager_v1* m_xdgDecorationManager = nullptr;
    wlr_server_decoration_manager* m_serverDecorationManager = nullptr;
    wlr_layer_shell_v1* m_layerShell = nullptr;
    wlr_foreign_toplevel_manager_v1* m_foreignToplevelManager = nullptr;
    wlr_ext_foreign_toplevel_list_v1* m_extForeignToplevelList = nullptr;
    wlr_ext_foreign_toplevel_image_capture_source_manager_v1* m_toplevelCaptureSourceManager = nullptr;
    wlr_export_dmabuf_manager_v1* m_exportDmabufManager = nullptr;
    wlr_screencopy_manager_v1* m_screencopyManager = nullptr;
    wlr_tearing_control_manager_v1* m_tearingControlManager = nullptr;
    wlr_ext_workspace_manager_v1* m_workspaceManager = nullptr;
    wlr_session_lock_manager_v1* m_sessionLockManager = nullptr;
    wlr_pointer_constraints_v1* m_pointerConstraints = nullptr;
    wlr_relative_pointer_manager_v1* m_relativePointerManager = nullptr;
    wlr_pointer_gestures_v1* m_pointerGestures = nullptr;
    wlr_virtual_keyboard_manager_v1* m_virtualKeyboardManager = nullptr;
    wlr_virtual_pointer_manager_v1* m_virtualPointerManager = nullptr;
    wlr_tablet_manager_v2* m_tabletManager = nullptr;
    wlr_idle_inhibit_manager_v1* m_idleInhibitManager = nullptr;
    wlr_keyboard_shortcuts_inhibit_manager_v1* m_shortcutsInhibitManager = nullptr;
    wlr_idle_notifier_v1* m_idleNotifier = nullptr;
    std::unique_ptr<ScreenActivityRecorder> m_screenActivity;
    bool m_idleInhibited = false;
    wlr_xdg_activation_v1* m_xdgActivation = nullptr;
    wlr_gamma_control_manager_v1* m_gammaManager = nullptr;
    wlr_output_manager_v1* m_outputManager = nullptr;
    // Layout mutations emit synchronously. Hold manager publication until a
    // multi-output transaction has reached its final logical state.
    bool m_deferOutputManagerConfig = false;
    uint64_t m_configuredCount = 0;
    std::unique_ptr<OutputManagerApply> m_outputApplyInFlight;
    std::deque<QueuedOutputConfig> m_queuedOutputConfigs;
    std::unique_ptr<DisplayLayoutStore> m_displayLayouts;
    wl_event_source* m_displayLayoutRestoreIdle = nullptr;
    // Test IPC: the next output-management commit fails, and the next GPU submit after it stalls this long (ms).
    int m_failNextOutputCommitStallMs = 0;
    // Test IPC: the next drawn configured state of an output is refused, as by a display that does not come up.
    bool m_failNextConfiguredCommit = false;

  public:
    void failNextOutputCommit(int stallMs) { m_failNextOutputCommitStallMs = stallMs; }
    void failNextConfiguredCommit() { m_failNextConfiguredCommit = true; }
    [[nodiscard]] bool takeConfiguredCommitFailure() { return std::exchange(m_failNextConfiguredCommit, false); }

  private:
    wlr_scene_tree* m_shellLayerTrees[kLayerCount]{};
    wlr_scene_tree* m_xdgTree = nullptr;
    wlr_scene_tree* m_overviewBlurTree = nullptr;
    wlr_scene_tree* m_blurCacheTree = nullptr;
    // Bottom-layer surfaces that cover the desktop (widget editing): over the blur cache, so their glass samples it and
    // their own frames leave it as it is, and under the windows like the rest of their layer.
    wlr_scene_tree* m_desktopCoverTree = nullptr;
    wlr_scene_tree* m_overviewTree = nullptr;
    wlr_scene_tree* m_dragTree = nullptr;
    wlr_scene_tree* m_dragIconTree = nullptr;
    wlr_scene_tree* m_effectLightTree = nullptr;
    wlr_scene_tree* m_fullscreenTree = nullptr;
    wlr_scene_tree* m_pinnedTree = nullptr;
    wlr_scene_tree* m_xwaylandUnmanagedTree = nullptr;
    wlr_scene_tree* m_imPopupTree = nullptr;
    wlr_scene_tree* m_lockTree = nullptr;
    // The greeter's last frame during the login cross (output/held_frame.h), above everything.
    wlr_scene_tree* m_heldFrameTree = nullptr;
    wlr_scene_tree* m_screenCornersTree = nullptr;
    wlr_scene_tree* m_stillTree = nullptr;
    wlr_scene_rect* m_lockBlank = nullptr;
    wlr_scene_rect* m_backdrop = nullptr;
    // The backdrop the blur caches last saw: an appearance reload that keeps it (a glass change) keeps the caches.
    struct AppliedBackdrop {
      std::array<float, 4> color;
      int x, y, width, height;
      bool operator==(const AppliedBackdrop&) const = default;
    };
    std::optional<AppliedBackdrop> m_appliedBackdrop;
    SessionActivity m_activity = SessionActivity::Active;
    RequestEpoch m_activationLockEpoch;
    RequestEpoch m_sessionActivityEpoch;
    // The one place the session activity changes; returns false for a transition nextActivity rejects.
    bool applyActivity(SessionEvent event);
    void leaveLock();
    // Name of the output that held keyboard focus when the session locked, so
    // unlocking restores focus there instead of wherever the cursor rests.
    // Empty when no window was focused or that output is gone.
    std::string m_lockFocusOutput;
    // The layout the lock left for one that types Latin letters; unlocking goes back to it. Empty when it stayed.
    std::string m_layoutBeforeLock;
    struct BindCooldown {
      std::string submap;
      uint32_t modifiers = 0;
      bool useMod = false;
      bool modifierOnly = false;
      uint32_t keysym = 0;
      WheelDirection wheel{};
      uint32_t mouseButton = 0;
      std::chrono::steady_clock::time_point lastTriggered;
    };
    std::vector<BindCooldown> m_bindCooldowns;
    trail::Repeats m_actionRepeats;
    std::unique_ptr<GlobalShortcutService> m_globalShortcutService;
    std::vector<std::string> m_activeSubmaps;
    // The last tick's instant: an output's earlier one is skipped, and several outputs can tick per vblank.
    double m_lastAnimTickMsec = 0;
    std::chrono::steady_clock::time_point m_startTime;

    // A fading copy of a closed window's scene tree. Owns that tree and destroys it once the fade completes.
    class CloseSnapshot : public Animatable {
    public:
      CloseSnapshot(
          Server& server, CloseSnapshotId id, Output* output, wlr_scene_tree* tree, wlr_scene_tree* content,
          std::vector<BorderSnapshot> borders, const wlr_box& box, int durationMs, const AnimationCurve& curve,
          std::string_view style, double scale, AnimationEvent event, ShadowSnapshot shadow, int topExtension, bool held
      );
      ~CloseSnapshot() override;

      [[nodiscard]] CloseSnapshotId id() const { return m_id; }
      void hold() { m_hold = Hold::Armed; }
      void release() { m_hold = Hold::None; }
      // Ends the snapshot: hidden and moved under `parking`, so its owner's tree can go. It is reaped as a settled one.
      void drop(wlr_scene_tree* parking);
      // Minimize: move and scale into the dock icon box on spring.close, and fade once most of the way is done
      // (rulebook P16 Return).
      void setTarget(const wlr_box& box, const std::array<double, 4>& speed);
      // What it shows and hides it for good; nullopt when it already ended.
      [[nodiscard]] std::optional<WindowMotion> take();
      // Place the captured box at a canvas origin in output-root coordinates, or hide it while its workspace is not
      // showing.
      void present(int canvasX, int canvasY, bool visible);

      [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
      bool tickAnimations(double nowMsec) override;
      [[nodiscard]] bool hasActiveAnimations() const override {
        return m_hold != Hold::None || m_alpha.animating() || m_slide.animating() || m_travel.animating();
      }
      [[nodiscard]] bool animatesOn(const Output* output) const override { return m_output == output; }

    private:
      void end();
      void applyPresentation();
      [[nodiscard]] bool targeted() const;
      // The target, or the box the close style shrinks to, in the tree's parent coordinates.
      [[nodiscard]] wlr_box endBox() const;
      void applyShrink(int width, int height);
      void applyFade();

      Server* m_server = nullptr;
      CloseSnapshotId m_id = kInvalidCloseSnapshot;
      wlr_scene_tree* m_tree = nullptr;
      wlr_scene_tree* m_content = nullptr;
      Output* m_output = nullptr;
      AnimatedValue m_alpha;
      AnimationEvent m_event = AnimationEvent::WindowsOut;
      // Slide style: vertical offset of the whole snapshot, 0 to 80.
      AnimatedValue m_slide;
      wlr_box m_captured{};
      int m_canvasX = 0;
      int m_canvasY = 0;
      bool m_visible = true;
      // A snapshot under the output's background layer is part of the shared blur input until its final frame.
      // popin/zoom end scale; 1.0 = no shrink.
      double m_shrinkTo = 1.0;
      // Minimize: the dock icon box in layout coordinates the snapshot moves and scales into.
      std::optional<wlr_box> m_target;
      // Progress from the captured box to m_target.
      AnimatedValue m_travel;
      wlr_box m_shown{}; // the box last presented, in the tree's parent coordinates
      bool m_taken = false;
      // Each copied buffer with its captured opacity, position and size relative to the content tree.
      struct Buffer {
        wlr_scene_buffer* node = nullptr;
        float baseOpacity = 1.0F;
        int x = 0;
        int y = 0;
        int width = 0;
        int height = 0;
        wlr_box fill{};
      };
      std::vector<Buffer> m_buffers;
      struct Rect {
        wlr_scene_rect* node = nullptr;
        std::array<float, 4> color{};
        wlr_box box{};
        int radius = 0;
      };
      std::vector<Rect> m_rects;
      struct Blur {
        wlr_scene_blur* node = nullptr;
        float baseAlpha = 1.0F;
        wlr_box box{};
        std::array<int, 4> radii{};
      };
      std::vector<Blur> m_blurs;
      int m_topExtension = 0;
      // A held snapshot stays as captured until released, or until kMaxCloseHoldMs after its first tick (Timing).
      enum class Hold : uint8_t { None, Armed, Timing };
      Hold m_hold = Hold::None;
      double m_heldSinceMsec = 0.0;
      std::vector<BorderSnapshot> m_borders;
      ShadowSnapshot m_shadow;
      bool m_retainedPersistent = false;
      bool m_retainedInPlace = false;
      bool m_retainedLight = false;
      // One buffer and nothing it does not cover: the built-in fade runs per buffer, without an offscreen capture.
      bool m_perBufferFade = false;
      int m_shadowWidth = 0;
      int m_shadowHeight = 0;
      wlr_box m_shadowHole{};
    };
    CloseSnapshotId m_nextCloseSnapshotId = 1;
    std::vector<Animatable*> m_animatables;
    std::vector<Animatable*> m_animatablesScratch;
    bool m_tickingAnimations = false;

    std::unique_ptr<GreeterChild> m_greeterChild; // greeter mode only
    ScreenCastCommand m_screenCastCommand;
    std::optional<ScreenCastCommand> m_pendingScreenCastCommand; // set only while m_screenCastConsent is Asking
    ScreenCastConsent m_screenCastConsent = ScreenCastConsent::NoShare;
#ifdef ANDROMEDA_TEST_IPC
    std::optional<uint64_t> m_frozenAnimationClockMsec;
    int64_t m_animationClockOffsetMsec = 0;
    struct SeatKeyboardForTestDeleter {
      void operator()(wlr_keyboard* keyboard) const;
    };
    std::unique_ptr<wlr_keyboard, SeatKeyboardForTestDeleter> m_seatKeyboardForTest;
    struct TouchForTestDeleter {
      void operator()(wlr_touch* touch) const;
    };
    struct MouseForTestDeleter {
      void operator()(wlr_pointer* pointer) const;
    };
    std::unique_ptr<wlr_touch, TouchForTestDeleter> m_touchForTest;
    std::unique_ptr<wlr_pointer, MouseForTestDeleter> m_mouseForTest;
    std::unique_ptr<wlr_pointer, MouseForTestDeleter> m_touchpadForTest;
#endif
    wlr_scene_tree* m_bannerTree = nullptr;
    std::unique_ptr<FpsOverlay> m_fpsOverlay;
    wlr_scene_tree* m_quitConfirmTree = nullptr;
    wlr_scene_tree* m_snapFlyoutTree = nullptr;
    wlr_scene_tree* m_snapAssistTree = nullptr;

    bool m_nested = false;
    // Last keymap compileKeymap built and the names it came from.
    XkbNames m_compiledKeymapNames;
    xkb_keymap* m_compiledKeymap = nullptr;
    bool m_stopping = false;
    bool m_applicationScopesRequired = false;
    bool m_sessionShutdownAvailable = false;
    SessionExit m_sessionExit = SessionExit::Idle;
    wl_event_source* m_sessionExitDeadline = nullptr;
    int m_sessionExitResultFd = -1;
    wl_event_source* m_sessionExitResultSource = nullptr;
    // $XDG_RUNTIME_DIR/<socket name><suffix>.
    [[nodiscard]] std::string waylandSocketPath(std::string_view suffix) const;
    // Listens again on the Wayland socket name after its file was deleted; false when another process owns the name.
    bool recoverWaylandSocket();
    // Takes $XDG_RUNTIME_DIR/<socket name>.lock into m_waylandLockFd; false when another process holds it.
    bool claimWaylandLock();
    std::string m_socketName;
    std::string m_systemdRunExecutable;
    std::string m_systemctlExecutable;
    std::string m_applicationScopePartOfProperty;
    std::string m_applicationScopeAfterProperty;
    SystemdControlEnvironment m_systemdControlEnvironment;
    ApplicationScopeEnvironmentArguments m_applicationScopeEnvironmentArguments;

    std::unique_ptr<InputCapture> m_inputCapture;
    uint32_t m_inputCaptureCapabilities = 0;
    // The request the consent panel asks about; dismissConfirmation answers it.
    struct ConsentInput {
      uint64_t id;
      std::string name;
    };
    struct ConsentCapture {
      uint64_t id;
    };
    std::variant<std::monostate, ConsentInput, ConsentCapture> m_consent;
    // Layer-shell answers for sandboxed apps in this session, keyed "sandbox_engine/app_id".
    std::unordered_set<std::string> m_allowedLayerShellApps;
    std::unordered_set<std::string> m_deniedLayerShellApps;
    std::optional<std::string> m_pendingLayerShellApp;
    // Made with the display (its saver posts to the event loop); never null after that.
    std::unique_ptr<LayerShellPermissions> m_layerShellPermissions;
    void promptLayerShellAccess();
    void resolveLayerShellAccess(bool allow);
    wl_event_source* m_backgroundFrameTimer = nullptr;
    bool m_backgroundFrameArmed = false;
    struct LaunchBusy {
      std::string token;
      std::string appId; // empty for compositor spawns: no busy cursor, no feedback, only the launch-time log
      std::chrono::steady_clock::time_point requestedAt;
      std::chrono::steady_clock::time_point deadline;
    };
    std::vector<LaunchBusy> m_launchBusy;
    wl_event_source* m_launchBusyTimer = nullptr;
    // dsk_surface_v1.launch_from: the icon the next app launch token takes (the shell sends it just before).
    struct LaunchFrom {
      wlr_box from{}; // layout
      Ref<Output> output;
      std::chrono::steady_clock::time_point at;
    };
    std::optional<LaunchFrom> m_launchFrom;
    std::unique_ptr<ov::AppIcons> m_appIcons; // created on first use; outlives its users (overview, snap assist, launch)
    std::vector<std::pair<std::string, std::unique_ptr<LaunchFeedback>>> m_launchFeedback; // by launch token
    void setLaunchFrom(wlr_surface* surface, const wlr_box& box);
    void dropLaunchFrom();
    void beginLaunchFeedback(const std::string& token, const std::string& appId);
    std::optional<wlr_box> finishLaunchFeedback(const std::string& token);
    std::unique_ptr<SystemdUnits> m_systemdUnits;
    std::unique_ptr<CpuBoost> m_cpuBoost;
    std::unique_ptr<qos::Controller> m_qos;
    // Open app switcher surfaces: the switcher lists every mapped window (its default scope), so all of them thaw.
    int m_windowSwitchers = 0;
    std::unique_ptr<AppsBus> m_appsBus; // after m_qos: its holds go through the controller
    void beginLaunchBusy(std::string token, std::string appId);
    void syncLaunchBusy();
    static int onLaunchBusyTimer(void* data);
    // Paces hidden `background_render` windows at their output's refresh rate; disarmed while none is hidden.
    wl_event_source* m_backgroundRenderTimer = nullptr;
    // The last tick, or when pacing began; empty while disarmed. Re-arms count from it, so frequent suspension syncs
    // cannot push a capped tick out forever.
    std::optional<std::chrono::steady_clock::time_point> m_backgroundRenderBase;
    // One-shot refresh when dynamic startup rules expire.
    wl_event_source* m_startupRulesTimer = nullptr;
    // libinput opens and sets up each input device on the main thread, one device per loop turn (~430 ms in total
    // at login on the HD 520 laptop, ~200 ms for the slowest device). It starts after the shell's first frame, or
    // after a fallback delay, so the shell's first round trips never wait for a device.
    enum class InputStart { Deferred, Scheduled, Started };
    InputStart m_inputStart = InputStart::Started;
    wlr_backend* m_libinputBackend = nullptr;
    wl_event_source* m_inputStartTimer = nullptr;
    // Fires when the devices present at start are added and their initial switch events delivered.
    wl_listener m_inputSettled{};
    static int onInputStartTimer(void* data);
    static void onInputSettled(wl_listener* listener, void* data);
    void scheduleInputStart(int delayMs);
    bool startInput();
    void inputSettled();
    void startWatchdog(const std::string& notifySocket);
    // The session environment import runs while start() continues; readiness and autostart wait for it. Under
    // systemd readiness reportReady() reads m_environmentImportFd; otherwise m_environmentImport watches it.
    enum class StartPhase { Starting, ImportingEnvironment, Started, Failed };
    StartPhase m_startPhase = StartPhase::Starting;
    wl_event_source* m_environmentImport = nullptr;
    int m_environmentImportFd = -1;
    const char* m_startupCmd = nullptr;
    static int onEnvironmentImported(int fd, uint32_t mask, void* data);
    bool startEnvironmentImport();
    bool reportReady();
    bool finishStart();
    // A window from the pre-crash list: the next window of that app id within 2 min maps where this one was.
    struct RestorePlacement {
      std::string appId;
      SessionPlacement placement;
    };
    std::vector<RestorePlacement> m_restorePlacements;
    uint64_t m_restorePlacementDeadlineMs = 0;
    void loadRestorePlacements(const std::filesystem::path& crashList);

  public:
    // Applies a pending pre-crash placement for `appId`; `consume` drops it once the view maps (docs/resilience.md §5).
    void applyRestorePlacement(std::string_view appId, ResolvedWindowRule& rule, bool consume);
    // Applies the placement xdg_session_v1.restore_toplevel asked for `toplevel`; `consume` drops it once it maps.
    void applyXdgSessionPlacement(wlr_xdg_toplevel* toplevel, ResolvedWindowRule& rule, bool consume);
    // Records where the session window of `toplevel` is before it unmaps.
    void xdgSessionWindowUnmapping(wlr_xdg_toplevel* toplevel);
    // Writes session.json and the xdg session store at most once a second (docs/resilience.md §5).
    void scheduleSessionSave();

  private:
    void saveSession();
    wl_event_source* m_sessionSaveTimer = nullptr;
    bool m_sessionSavePending = false;
    // docs/resilience.md §4: a crash must never show a locked desktop unlocked.
    [[nodiscard]] static std::string lockFilePath();
    void enterRestartLock();
    wl_event_source* m_restartLockEscape = nullptr;
    bool m_lockFileManaged = false;
    wl_event_source* m_watchdogTimer = nullptr;
    std::unique_ptr<HangWatch> m_hangWatch;
    bool m_stuckSubmitReported = false;
    SubmitWatch m_submitWatch;
    // One-shot after resume: logs each output that should show something and presented nothing.
    wl_event_source* m_resumeCheckTimer = nullptr;
    // The session compositor's logind PrepareForSleep feed: Sleep and Resume for applyActivity, and the watchdog pause.
    std::unique_ptr<SleepWatch> m_sleepWatch;
    void onPrepareForSleep(bool sleeping);
    int m_watchdogIntervalMs = 0;
    long long m_watchdogUsec = 0;
    std::string m_notifySocket;
    // Snapshot events to IPC subscribers and the provider, at most one per kIpcSnapshotIntervalMs per family. Null in
    // greeter mode, which has no control socket.
    std::unique_ptr<EventPacer> m_ipcWindowsPacer;
    std::unique_ptr<EventPacer> m_ipcWorkspacesPacer;
    std::unique_ptr<EventPacer> m_ipcLayersPacer;
    std::unique_ptr<EventPacer> m_ipcOutputsPacer;
    wl_event_source* m_lidStateReconcileIdle = nullptr;
    wl_event_source* m_lidHoldReconcileIdle = nullptr;
    wl_event_source* m_lidResumeTimer = nullptr;
    // Names of the panels the lid held off when dsk_output_manager_v1 last reported lid_hold.
    std::vector<std::string> m_lidHeldReported;
    // The last lid switch went away while the session was active (not a libinput suspend): no lid holds a panel until
    // a lid switch comes back.
    bool m_lidSourcesLost = false;
    std::unique_ptr<OrientationWatch> m_orientationWatch;
    wl_event_source* m_tabletUseTimer = nullptr;
    // usedAsTablet as of the last settled reading.
    bool m_tabletUse = false;
    // The edge that was up when the user picked a transform by hand.
    std::optional<PanelEdgeUp> m_turnDismissed;
    // rotationStatus of every output when dsk_output_manager_v1 last reported it.
    std::vector<std::string> m_rotationReported;
#ifdef ANDROMEDA_TEST_IPC
    std::optional<bool> m_testTablet;
    std::optional<PanelEdgeUp> m_testPanelEdge;
    std::optional<LidStateCoordinator::SourceId> m_testLidSource;
#endif
    wl_event_source* m_displacedRestoreIdle = nullptr;
    wl_event_source* m_suspensionSyncIdle = nullptr;
    // Coalesces renderer-loss notifications until their signal dispatch and
    // active render calls have unwound.
    wl_event_source* m_rendererRecoveryIdle = nullptr;
    struct DisplacedWorkspaceSelection {
      std::string outputName;
      std::string workspaceName;
      size_t workspaceIndex = 0;
      bool workspaceNamed = false;
    };
    // Output objects do not survive physical hotplug, so selected workspaces
    // wait here until the output with the same stable name returns.
    std::vector<DisplacedWorkspaceSelection> m_displacedWorkspaceSelections;
    // Name to give the next output the backend hands over, set while createHeadlessOutput is adding one.
    std::string m_pendingOutputName;
    // The mode output-create asked for: the new output's first configured state stages it.
    std::optional<OutputMode> m_pendingOutputMode;
    // SIGINT / SIGTERM, delivered on the event loop rather than in a signal
    // handler, so shutdown runs ordinary code instead of async-signal-safe code.
    wl_event_source* m_signalSources[2]{};

    wl_listener m_clientCreated{};
    wl_listener m_newOutput{};
    wl_listener m_newInput{};
    wl_listener m_newXdgToplevel{};
    wl_listener m_setXdgToplevelTag{};
    wl_listener m_setXdgToplevelIcon{};
    wl_listener m_systemBellRing{};
    wl_listener m_newXdgDialog{};
    wl_listener m_newXdgPopup{};
    wl_listener m_newXdgDecoration{};
    wl_listener m_newLegacyDecoration{};
    wl_listener m_newLayerSurface{};
    wl_listener m_newSessionLock{};
    wl_listener m_newPointerConstraint{};
    wl_listener m_newVirtualKeyboard{};
    wl_listener m_newVirtualPointer{};
    wl_listener m_newIdleInhibitor{};
    wl_listener m_newShortcutsInhibitor{};
    wl_listener m_newImageCopySession{};
    // Live ext-image-copy-capture sessions, the cursor-metadata pacing gate reads them per output, then
    // per client, to find the cursor session attached to that output's source.
    std::vector<std::unique_ptr<ImageCopySessionWatch>> m_imageCopySessions;
    wl_listener m_newActivationToken{};
    wl_listener m_requestActivate{};
    wl_listener m_workspaceCommit{};
    wl_listener m_setGamma{};
    wl_listener m_outputManagerApply{};
    wl_listener m_outputPowerSetMode{};
    wl_listener m_outputManagerTest{};
    wl_listener m_outputLayoutChange{};
    wl_listener m_toplevelCaptureRequest{};
    wl_listener m_rendererLost{};
    wl_listener m_padKeyboardFocusChange{};
    // The IPC layer listing reports which layer surface holds the keyboard.
    wl_listener m_layerKeyboardFocusChange{};
    wl_listener m_dataControlFocusChange{};

    std::unique_ptr<KeyboardLeds> m_keyboardLeds;
    std::vector<std::unique_ptr<ShortcutsInhibitorWatch>> m_shortcutsInhibitors;
    SurfaceLayoutMemory m_surfaceLayouts;
    XkbNames m_systemKeymap;
    // localed D-Bus reads; created at the first input config reload.
    std::unique_ptr<MainLoopWorker> m_keymapWorker;
    // Delivers async file write results (protocol/async_file_writer) to the loop.
    std::unique_ptr<MainLoopWorker> m_fileWriteDone;
    std::unique_ptr<SystemKeymapQuery> m_keymapQuery;
    Keyboard* m_keyboardLayoutSource = nullptr;
    Keyboard* m_keyboardInputSource = nullptr;
    ModifierTapState m_modifierTap;
    LidStateCoordinator m_lidState;
    std::vector<std::unique_ptr<VirtualPointerDevice>> m_virtualPointers;
    // Output-management choices are session state. Preserve them across
    // backend object recreation, without transferring a choice between
    // different identified monitors. An output-policy config reload clears
    // them.
    OutputEnableOverrides m_outputEnableOverrides;
    ConnectorHdrState m_connectorHdrState;
    Dirty m_dirty = Dirty::None;
    FocusManager m_focus{*this};

    // These containers are emptied at their teardown slot below but their storage lives to the end, as later steps
    // (client destruction, wl_display_destroy) still read them.
    std::vector<std::unique_ptr<Output>> m_outputs;
    std::vector<std::unique_ptr<SwitchDevice>> m_switchDevices;
    std::vector<std::unique_ptr<TabletDevice>> m_tabletDevices;
    std::vector<std::unique_ptr<TabletPadDevice>> m_tabletPads;
    std::vector<std::unique_ptr<TouchDevice>> m_touchDevices;
    std::vector<std::unique_ptr<PointerDevice>> m_pointers;
    std::vector<std::unique_ptr<Keyboard>> m_keyboards;
    std::unique_ptr<AssistKeyboard> m_assistKeyboard; // destroyed by clearKeyboards()
    std::unique_ptr<AssistPointer> m_assistPointer;   // destroyed by clearKeyboards()
    std::unique_ptr<HoverClicker> m_hoverClicker;     // destroyed by clearKeyboards()
    std::unique_ptr<LargeTextReader> m_largeText;     // destroyed by clearKeyboards()
    std::unique_ptr<ScreenReader> m_screenReader;     // destroyed by clearKeyboards()
    ManualShortcutsInhibit m_manualShortcutsInhibit;
    ViewRegistry m_registry;
    std::vector<std::unique_ptr<LayerSurface>> m_layerSurfaces;
    // unique_ptr because the registry holds raw pointers to these: a vector of
    // values would move them out from under it on reallocation.
    std::vector<std::unique_ptr<CloseSnapshot>> m_closeSnapshots;
    std::vector<std::unique_ptr<PopupReturn>> m_popupReturns;

    // Above the teardown block: destroyDisplay releases them before wl_display_destroy, so they must outlive its step.
    // Recreates the Wayland and IPC socket files when something deletes them (socket_recovery.h).
    std::unique_ptr<SocketRecovery> m_socketRecovery;
    // Inode of the Wayland socket's lock file this process holds; 0 when it holds none.
    ino_t m_waylandLockIno = 0;
    bool m_waylandSocketAdopted = false;
    // A lock this process took itself: for an adopted systemd socket, or in a recovery after the lock file was deleted.
    int m_waylandLockFd = -1;

    // Teardown block. Members die in reverse declaration order, so each line must sit below everything it needs alive.
    // A TeardownStep runs a non-destruction step at its exact slot. Steps stay inert until the constructor finishes,
    // so a failed start leaves wlroots objects as the old leaking path did.
    bool m_teardownArmed = false;
    struct TeardownStep {
      Server* server;
      void (Server::*step)();
      ~TeardownStep() {
        if (server->m_teardownArmed) {
          (server->*step)();
        }
      }
      TeardownStep(Server* owner, void (Server::*fn)()) : server(owner), step(fn) {}
      TeardownStep(const TeardownStep&) = delete;
      TeardownStep& operator=(const TeardownStep&) = delete;
    };
    void clearOutputs();
    void clearKeyboards();
    void clearManualShortcutsInhibit();
    void clearRegistry();
    void clearLayerSurfaces();
    void clearCloseSnapshots();
    void destroyDisplay();
    void destroyWlrCore();
    void destroyClients();
    void removeEventSources();
    void unlinkPointers();
    void unlinkTouchDevices();
    void unlinkTabletPads();
    void unlinkTabletDevices();
    void unlinkSwitchDevices();
    void dropMirrorSources();
    void denyDataControl();

    TeardownStep m_stepDisplay{this, &Server::destroyDisplay};
    std::unique_ptr<BackendManager> m_backendManager;
    TeardownStep m_stepWlrCore{this, &Server::destroyWlrCore};
    std::unique_ptr<ScratchpadManager> m_scratchpadManager;
    std::unique_ptr<QuitConfirm> m_quitConfirm;
    std::unique_ptr<SnapFlyout> m_snapFlyout;
    std::unique_ptr<TitleBarMotion> m_titleBarMotion;
    std::unique_ptr<SnapAssist> m_snapAssist;
    std::unique_ptr<SyncobjSupersededRelease> m_syncobjSupersededRelease;
    std::unique_ptr<SyncobjUnmapRelease> m_syncobjUnmapRelease;
    std::unique_ptr<SyncobjAcquireBarrier> m_syncobjAcquireBarrier;
    std::unique_ptr<ShmResidencyBarrier> m_shmResidencyBarrier;
    std::unique_ptr<ColorManager> m_colorManager;
    std::unique_ptr<CommitTimingManager> m_commitTimingManager;
    std::unique_ptr<DskSurfaceManager> m_dskSurfaces;
    std::unique_ptr<XdgSessionManager> m_xdgSessions;
    std::unique_ptr<BackgroundEffectManager> m_backgroundEffects;
    std::unique_ptr<FifoManager> m_fifoManager;
    std::unique_ptr<AppMenuRegistry> m_appMenus;
    std::unique_ptr<FocusGrabManager> m_focusGrabs;
    std::unique_ptr<ToplevelThumbnailManager> m_toplevelThumbnails;
    TeardownStep m_stepClients{this, &Server::destroyClients};
    std::unique_ptr<DesktopShell> m_desktopShell;
    KeybindSource m_keybindSource = KeybindSource::Program;
    std::unique_ptr<DesktopOutputManager> m_desktopOutputManager;
    std::unique_ptr<DesktopSettingsManager> m_desktopSettingsManager;
    TeardownStep m_stepEventSources{this, &Server::removeEventSources};
    std::unique_ptr<Cursor> m_cursor;
    std::unique_ptr<Gestures> m_gestures;
    std::unique_ptr<Magnifier> m_magnifier; // outlives the seat, the relay and the outputs, which report to it
    std::unique_ptr<Seat> m_seat;
    TeardownStep m_stepDataControl{this, &Server::denyDataControl};
    std::unique_ptr<InputMethodRelay> m_inputMethodRelay;
    std::unique_ptr<KeyboardLift> m_keyboardLift;
    TeardownStep m_stepOutputs{this, &Server::clearOutputs};
    // Releases its held screens while their outputs live.
    std::unique_ptr<StillCapture> m_stillCapture;
    TeardownStep m_stepSwitchDevices{this, &Server::unlinkSwitchDevices};
    TeardownStep m_stepTabletDevices{this, &Server::unlinkTabletDevices};
    TeardownStep m_stepTabletPads{this, &Server::unlinkTabletPads};
    TeardownStep m_stepTouchDevices{this, &Server::unlinkTouchDevices};
    TeardownStep m_stepPointers{this, &Server::unlinkPointers};
    TeardownStep m_stepManualShortcutsInhibit{this, &Server::clearManualShortcutsInhibit};
    TeardownStep m_stepMirror{this, &Server::dropMirrorSources};
    TeardownStep m_stepKeyboards{this, &Server::clearKeyboards};
    std::unique_ptr<EisInput> m_eisInput;
    std::unique_ptr<Xwayland> m_xwayland;
    TeardownStep m_stepRegistry{this, &Server::clearRegistry};
    TeardownStep m_stepLayerSurfaces{this, &Server::clearLayerSurfaces};
    std::unique_ptr<SessionLock> m_sessionLock;
    std::unique_ptr<ConfigBanner> m_configBanner;
    std::unique_ptr<ShellNotice> m_shellNotice;
    std::unique_ptr<ScreenCorners> m_screenCorners;
    TeardownStep m_stepCloseSnapshots{this, &Server::clearCloseSnapshots};
    std::unique_ptr<HintRect> m_insertHint;
    std::unique_ptr<Ipc> m_ipc;
    std::unique_ptr<Provider> m_provider;
    std::unique_ptr<ConfigWatcher> m_configWatcher;
    // The config files, and the color profiles they name.
    void watchFiles();
    // Reads a color profile again when another file took its name.
    void refreshColorProfiles();
    // Destroyed first: ~Overview runs teardown(), which notifies m_ipc.
    std::unique_ptr<Overview> m_overview;
  };

} // namespace andromeda
