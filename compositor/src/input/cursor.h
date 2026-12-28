#pragma once
#include "config/keybind_parse.h"
#include "core/animation.h"
#include "input/finger_scroll.h"
#include "input/large_pointer.h"
#include "input/pointer_shake.h"
#include "scene/ssd_frame_geometry.h"
#include "util/listener.h"
#include "util/tracked.h"
#include "view/snap.h"
#include "workspace/drop_target.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>
#include <wayland-server-core.h>

struct wlr_buffer;
struct wlr_cursor;
struct wl_event_source;
struct wlr_input_device;
struct wlr_output;
struct wlr_pointer_axis_event;
struct wlr_pointer_constraint_v1;
struct wlr_seat_client;
struct wlr_surface;
struct wlr_tablet;
struct wlr_tablet_tool;
struct wlr_tablet_v2_tablet_tool;
struct wlr_xcursor_manager;

namespace andromeda {

  class LayerSurface;
  class Layout;
  class Output;
  class Server;
  class View;
  class Workspace;
  struct Keybind;
  struct ResizeGrab;
  struct SsdFrameHit;

  class Cursor {
    struct PassthroughGrab {};
    // What the drop does with the dragged window. A press of the free mouse
    // button retargets it (input.window_drag_toggle). The window's own state is
    // only changed at the drop, so a transition the window refuses (a
    // fullscreen window cannot be pinned) cannot strand it outside the layout.
    enum class DragTarget : uint8_t { Tiled, Floating, Pinned };
    struct MoveGrab {
      View* view = nullptr;
      // From the window's origin to the pointer, at the size the window rests at.
      double offsetX = 0;
      double offsetY = 0;
      // The drag gave the window another size, so the grip follows the size on screen until that one is reached.
      bool resized = false;
      DragTarget target = DragTarget::Tiled;
      // Floating workspace moves commit each pointer position instead of holding a layout slot until release.
      bool floatingLayout = false;
      // Where a pin toggle sends the window when it turns pinning off: back to
      // the layout when that is where the window was pinned from, otherwise
      // floating.
      DragTarget unpinned = DragTarget::Tiled;
      // Layout bookkeeping for a drop back into the strip. It survives a
      // retarget, so toggling out and back restores the source column width.
      Ref<Workspace> sourceWorkspace; // null once it is gone
      int sourceColumn = -1;
      std::optional<DropColumnWidth> sourceWidth;
      // Where a drag that ends without a drop puts the tile back.
      std::optional<TileSlot> sourceSlot;
      DropTarget drop;
      std::optional<SnapSpot> snap; // a half or quarter from an edge, or a Snap Layouts zone from the flyout
      Output* snapOutput = nullptr;
      int preDragX = 0;
      int preDragY = 0;
      wlr_box preDragArea{};
      Output* dwellOutput = nullptr;
      uint32_t dwellEdges = 0;
      bool dwellReady = false;
      // Tiled and title bar moves wait for the drag threshold before taking over presentation.
      bool pending = true;
      double startX = 0;
      double startY = 0;
      // The pointer at the last drag physics update.
      double lastX = 0;
      double lastY = 0;
      // The view's drag physics took the grab; without it the drag makes no drag physics calls.
      bool physics = false;
    };
    struct FloatingResizeGrab {
      View* view = nullptr;
      double offsetX = 0;
      double offsetY = 0;
      int geometryX = 0;
      int geometryY = 0;
      int geometryWidth = 0;
      int geometryHeight = 0;
      uint32_t edges = 0;
    };
    struct TiledResizeGrab {
      View* view = nullptr;
      Ref<Workspace> workspace; // null once it is gone
      double startX = 0;
      double startY = 0;
      // Where the pointer was at the last applied step: a restarted session goes on from there.
      double appliedX = 0;
      double appliedY = 0;
      uint32_t edges = 0;
      std::unique_ptr<ResizeGrab> session;
      // The session addresses columns and rows by index, so it holds only while the layout keeps this arrangement.
      std::vector<std::vector<View*>> arrangement;
      // Pointer motion that arrived while the workspace held a switch for its clients, applied once it lands.
      bool deferred = false;
    };
    struct ScrollDragGrab {
      uint32_t button = 0;
      double lastX = 0;
      double lastY = 0;
    };
    // A Mod+right-click awaiting enough pointer motion to become a resize. The
    // real grab would drop the maximize bookkeeping the double-click toggle
    // restores from (scrolling clears the saved width fraction at grab start);
    // as a grab state the press still sits behind the release, swallow,
    // isPassthrough() and reset paths. The edges are the press point's, since
    // the thirds zones make them position-sensitive.
    struct PendingResizeGrab {
      View* view = nullptr;
      uint32_t button = 0;
      double startX = 0;
      double startY = 0;
      uint32_t edges = 0;
      // Where the edges were resolved; a layout or axis change invalidates them
      // (a floating press keeps nullptr: its edges are plain flags).
      Ref<Workspace> workspace;
      Layout* layout = nullptr;
    };
    using GrabState =
        std::variant<PassthroughGrab, MoveGrab, FloatingResizeGrab, TiledResizeGrab, PendingResizeGrab, ScrollDragGrab>;

    struct TabletToolState {
      Cursor* cursor = nullptr;
      wlr_tablet_tool* tool = nullptr;
      wlr_tablet_v2_tablet_tool* v2 = nullptr;
      // Deliver via wl_pointer instead of tablet-v2.
      bool emulating = false;
      bool tipDown = false;
      bool inProximity = false;
      // Last absolute position, 0..1.
      double x = 0;
      double y = 0;
      // Last tilt pair.
      double tiltX = 0;
      double tiltY = 0;
      Listener destroy;
      Listener setCursor;

      TabletToolState() = default;
      TabletToolState(const TabletToolState&) = delete;
      TabletToolState& operator=(const TabletToolState&) = delete;
    };

  public:
    explicit Cursor(Server& server);
    ~Cursor();

    Cursor(const Cursor&) = delete;
    Cursor& operator=(const Cursor&) = delete;

    [[nodiscard]] wlr_cursor* wlr() const { return m_cursor; }
    [[nodiscard]] bool visible() const { return !m_cursorHidden; }
    // Re-sends the pointer to the cursor effect after outputs were added, moved or removed. wlr_cursor must have
    // clamped the pointer onto the new layout first.
    void handleOutputLayoutChange();
    // A client holds the pointer still and reads raw motion.
    [[nodiscard]] bool pointerLocked() const;
    // A client holds the pointer still or keeps it in a region.
    [[nodiscard]] bool pointerConstrained() const { return m_activeConstraint != nullptr; }
    // Re-resolve pointer focus against the surface under the cursor.
    void refreshPointerFocus();
    [[nodiscard]] wlr_xcursor_manager* xcursorManager() const { return m_xcursorManager; }
    [[nodiscard]] bool isPassthrough() const;
    [[nodiscard]] bool canCaptureInput() const;
    void setInputCaptured(bool captured);
    [[nodiscard]] View* grabbedView() const;
    // True when the grab holds `view` or layout state of its workspace, so unmapping `view` must end the grab. A grab
    // on another window and workspace (a floating resize, a move elsewhere) goes on.
    [[nodiscard]] bool grabDependsOn(const View* view) const;
    // True while `view` is under an interactive move and spans outputs
    // unclipped. Layout code must not re-clip it during the drag.
    [[nodiscard]] bool isDraggingView(const View* view) const;
    // Presents the dragged window after its size on screen changed, with the pointer's grip on it unchanged.
    void followGrabbedSize();
    // Lets the pointer's newest position take effect, on what it holds or on what lies under it: call it before a frame
    // and before any other input.
    void flushMotion();
    // True while an interactive move will drop its window back into the tiled
    // layout, so layout-directed input (wheel scrolling, insert hints) applies
    // to the drag.
    [[nodiscard]] bool isDraggingIntoLayout() const;
    // Pending presses do not own geometry until they become an actual resize.
    [[nodiscard]] bool isResizingView(const View* view) const;
    // A tiled resize updates every view in its workspace without size
    // animations trailing the pointer.
    [[nodiscard]] bool isResizingWorkspace(const Workspace* workspace) const;
    // Applies pointer motion a tiled resize on this workspace deferred while its last step waited for clients.
    void resumeTiledResize(const Workspace* workspace);

    // The app's process opened a window: its scrolling is measured before a finger reaches it.
    void windowOpened(View& view);
    void attachInputDevice(wlr_input_device* device);
    // wlr_cursor detaches a destroyed device itself; no release comes for the buttons it held.
    void inputDeviceGone(const wlr_input_device* device);
    // Absolute motion from the device then spans only the output.
    void mapInputToOutput(wlr_input_device* device, wlr_output* output);
    void applyConfig();
    // Discard partial notches when compositor-owned wheel input changes context.
    void resetWheelAccumulation();
    // Data-device drags can scroll a scrolling workspace while held at its
    // primary-axis edge. Seat owns the drag lifecycle; Cursor owns its pointer
    // position and timer-driven motion.
    void beginToplevelDrag(View* view, int x, int y, bool tileOnDrop);
    void finishToplevelDrag(bool place);
    [[nodiscard]] View* toplevelDragView() const { return m_toplevelDrag ? grabbedView() : nullptr; }
    void handleDataDragStarted();
    void handleDataDragEnded();
    void setCursorSurface(wlr_surface* surface, int32_t hotspotX, int32_t hotspotY, wl_client* owner);
    void setXcursor(const char* name);
    // Shows the current image again, so an output that drew it in software can move it back to its hardware plane.
    void restorePlane();
    // Rulebook §10: the arrow becomes the busy cursor (arrow + spinner) while an app launch is pending.
    void setLaunchBusy(bool busy);
    void noteActivity();
    void hideCursor();
    bool beginMove(View* view, uint32_t button, bool deferUntilThreshold = false);
    bool beginResize(View* view, uint32_t edges, uint32_t button);
    // A null seat client is an X11 move/resize request, which carries no serial.
    void beginClientMove(View* view, wlr_seat_client* seatClient, uint32_t serial);
    // A second title-bar press within the double-click time: exits fullscreen or toggles maximize.
    bool titleBarDoubleClick(View* target, uint32_t timeMsec, double x, double y);
    void beginClientResize(View* view, wlr_seat_client* seatClient, uint32_t serial, uint32_t edges);
    void resetMode();
    // Warp the cursor to a layout position and run the motion pipeline (pointer focus, xcursor, pointer-output
    // tracking, idle) without letting pointer crossing replace an explicit keyboard-focus choice. Output actions use it
    // so the cursor reaches the target monitor while the window the action focused keeps its focus.
    void warpToPreservingFocus(double lx, double ly);
    // Warp to the visible logical center of a view after flushing any pending tiled arrangement. The explicit focus
    // choice is preserved while the cursor crosses other surfaces on its way there.
    bool warpToView(View& view);
    // Where a view rests once pending arrangement settles, in layout coordinates.
    wlr_box viewTargetBox(View& view);
    // A layout-mode reload can replace the layout that owns a tiled resize.
    void cancelStaleTiledResize();
    // End the pointer grabs whose meaning depends on the workspace axis before a
    // layout change: pointer strip scrolling and a tiled resize session. Move and
    // floating resize keep running.
    void cancelLayoutInteraction();
    void handleNewConstraint(wlr_pointer_constraint_v1* constraint);
    // A fullscreen game that has the focus and asked for the mouse gets it, also when the pointer rests on another
    // display: focus that came from the keyboard brings the pointer along. Any other window leaves the pointer alone.
    void bringPointerToGame(View& view);
    void clearConstraint();
    // Recompute compositor cursor (mod-held resize/move affordance, or active grab).
    void refreshInteractiveCursor();
    // Re-resolve what lies under a stationary cursor on `output` once its content has settled, so the client under it
    // sees the pointer where it is drawn.
    // False while content under the pointer still moves: the caller asks again on a later frame.
    bool refreshPointerContents(const Output* output);
    // What lies at a point changed and no frame follows from it (a new input region): the output under the pointer
    // re-resolves it once, at the next idle.
    void refreshAfterHitChange();
    // Hide immediately after a non-modifier key press when configured.
    void noteTyping();
    // A logical focus change can leave the pointer over a different window without crossing a scene boundary. Let the
    // next eligible pointer or tablet hover re-evaluate focus once.
    void invalidateHoverFocus() { m_hoverFocusInvalidated = true; }
    // With follows_mouse = "always", focus the window under a stationary pointer once the scene settles after a change
    // nobody aimed at a window: a workspace switch, a close, a layout command. Any later focus choice cancels it.
    void refocusAfterSceneChange();
    // Under sloppy and always: the window under a still pointer takes focus once the switch settles.
    void refocusAfterWorkspaceSwitch();
    void cancelSceneRefocus() { setSceneRefocus(SceneRefocus::Idle); }
    // A waiting refocus runs again: an arrange that moves nothing draws no frame to retry it.
    void resumeSceneRefocus() {
      if (m_sceneRefocus == SceneRefocus::Waiting) {
        setSceneRefocus(SceneRefocus::Queued);
      }
    }
    // A keyboard escape from confinement must wait for an actual pointer re-entry before hover can refocus it.
    void releaseRuleConfinement(View& view);
    // Compositor-owned cursor override for grabs the Cursor does not track
    // (overview drag). nullptr restores the client cursor.
    void overrideCursor(const char* name) { setCompositorCursor(name); }
    [[nodiscard]] bool compositorOwnsCursor() const { return m_compositorOwnsCursor; }
    // Presses and one touch point that arrive while the overview zooms back in wait for the close to land, then reach
    // what is under the pointer or finger at that moment. A press released during the close arrives as a click.
    void deliverCloseHeldInput();
    void dropCloseHeldInput();
#ifdef ANDROMEDA_TEST_IPC
    struct RenderedCursorStateForTest {
      uint32_t textureWidth = 0;
      uint32_t textureHeight = 0;
      uint32_t renderWidth = 0;
      uint32_t renderHeight = 0;
    };

    [[nodiscard]] std::string clientCursorSourceForTest() const;
    [[nodiscard]] std::string clientCursorNameForTest() const { return m_clientCursorShape; }
    [[nodiscard]] bool clientCursorFromXwaylandForTest() const { return m_clientCursorFromXwayland; }
    [[nodiscard]] std::string xcursorNameForTest() const {
      return m_activeXcursorName.empty() ? std::string{} : std::string(effectiveXcursor(m_activeXcursorName.c_str()));
    }
    [[nodiscard]] std::optional<RenderedCursorStateForTest> renderedCursorStateForTest() const;
    [[nodiscard]] double magnificationForTest() const { return m_largePointer.magnification(); }
#endif

    // The only ways compositor code may change pointer focus. While a client holds an implicit grab (any button down,
    // no client drag) focus stays on the surface that received the press: wlroots drops its pressed-button bookkeeping
    // on every focus change, which would leave the client with a button held forever. An already focused surface
    // receives a motion instead, so a press never uses a position from before the surface moved under the cursor.
    void setPointerFocus(wlr_surface* surface, double sx, double sy, uint32_t timeMsec);
    void clearPointerFocus();
    // Clear pointer focus even while a client holds a button: a session lock
    // takes the seat away entirely, and a tablet handing a stroke back to
    // tablet-v2 must not leave the surface receiving doubled input.
    void clearPointerFocusOverridingGrab();
    // Record the cursor shape the focused client asked for, so a compositor
    // override can hand it back without making the client resend it.
    void setCursorShape(const char* name, wl_client* owner);
    // Pointer focus moved: keep cursor state while focus remains within its
    // owning Wayland client. Otherwise forget it, and let an empty focus fall
    // back to the default cursor.
    void notePointerFocusChange(wlr_surface* newSurface);

  private:
    static void onMotion(Cursor* self, void* data);
    static void onMotionAbsolute(Cursor* self, void* data);
    static void onButton(Cursor* self, void* data);
    static void onAxis(Cursor* self, void* data);
    static void onFrame(Cursor* self, void* data);
    static void onConstraintDestroy(Cursor* self, void* data);
    static void onTouchDown(Cursor* self, void* data);
    static void onTouchUp(Cursor* self, void* data);
    static void onTouchMotion(Cursor* self, void* data);
    static void onTouchCancel(Cursor* self, void* data);
    static void onTouchFrame(Cursor* self, void* data);
    static void onTabletToolAxis(Cursor* self, void* data);
    static void onTabletToolProximity(Cursor* self, void* data);
    static void onTabletToolTip(Cursor* self, void* data);
    static void onTabletToolButton(Cursor* self, void* data);
    static void onToolDestroy(TabletToolState* watch, void* data);
    static void onToolSetCursor(TabletToolState* watch, void* data);

    void handleMotion(void* data);
    void handleMotionAbsolute(void* data);
    void handleButton(void* data);
    void handleAxis(void* data);
    // Step through the tabs of the bar under the pointer by the wheel's notches. False when no bar that takes the
    // wheel is there.
    bool scrollTabBar(const wlr_pointer_axis_event* event, int orientation);
    void handleFrame();
    void handleConstraintDestroy();
    // Hover to click counts a rest after the user's own moves only. `absolute`: the device points at the screen.
    void hoverMoved(bool absolute = false);
    void hoverWarped();
    // The content under a touch: the magnifier shows it elsewhere than it lies.
    void touchPoint(wlr_input_device& device, double x, double y, double* lx, double* ly) const;
    void hoverPointerLock();
    void handleTouchDown(void* data);
    void handleTouchUp(void* data);
    void handleTouchMotion(void* data);
    void handleTouchCancel(void* data);
    void handleTouchFrame();
    void handleTabletToolAxis(void* data);
    void handleTabletToolProximity(void* data);
    void handleTabletToolTip(void* data);
    void handleTabletToolButton(void* data);

    void warpTo(double lx, double ly, bool allowFocusChange);
    void processMotion(uint32_t timeMsec, double oldX, double oldY, bool allowFocusChange = true);
    void processButton(uint32_t timeMsec, uint32_t button, wl_pointer_button_state state);
    void dispatchButton(uint32_t timeMsec, uint32_t button, wl_pointer_button_state state);
    // The press of the left button or the pen tip that a client got, followed for the tap in a text field.
    void beginTapPress(wlr_surface* surface, bool pen);
    void followTapPress();
    // `lifted`: the client got the release.
    void endTapPress(bool lifted);
    void updatePointerOutput(bool allowFocusChange = true);
    View* hoverFocus(
        View* view, wlr_surface** surface, double* sx, double* sy, LayerSurface** layer, double oldX, double oldY
    );
    // Queued owns m_sceneRefocusIdle; Waiting re-queues on the next pointer-contents refresh, once content settles.
    enum class SceneRefocus : uint8_t { Idle, Waiting, Queued };
    // Whether focus stays put while the pointer rests over `view`: a confinement the keyboard escaped, or a parent of
    // the focused transient (except after an explicit strip scroll revealed the parent).
    bool hoverKeepsFocus(View& view, bool afterStripScroll) const;
    void setSceneRefocus(SceneRefocus next);
    static void onSceneRefocusIdle(void* data);
    void applySceneRefocus();
    static void onHitRefreshIdle(void* data);
    // The pointer moved. Focus, hover and the client under it follow at once, then once per frame: a mouse reports up
    // to 8000 moves a second, and a frame shows only the newest one.
    void queueMotion(uint32_t timeMsec, double oldX, double oldY);
    // False where a client gets every move: a held button (strokes), a constraint, a relative pointer, a game or a
    // window that fills the screen.
    [[nodiscard]] bool motionWaits() const;
    void deferGrabMotion();
    void flushGrabMotion();
    void processMove();
    void presentGrabbedViewSpanning();
    // The pointer's offset in the window at the size on screen.
    [[nodiscard]] static std::array<double, 2> shownGrip(const MoveGrab& grab);
    // Where that grip puts the window, and where a drop leaves it once its size has settled.
    [[nodiscard]] std::array<int, 2> grabbedOrigin(const MoveGrab& grab) const;
    [[nodiscard]] std::array<int, 2> dropOrigin(const MoveGrab& grab) const;
    // The window is about to take this size; the grip stays over the same fraction of it.
    void resizeGrip(MoveGrab& grab, int width, int height);
    // Take the window out of the layout and into the drag presentation, once
    // the pointer has committed to the drag.
    void beginDrag(MoveGrab& grab);
    void updateDropTarget();
    void updateSnapPreview();
    void clearSnapPreview();
    static int onSnapDwellTimer(void* data);
    // Free mode: a pointer that rests on an SSD maximize button opens the Snap Layouts flyout under it; the flyout it
    // opened closes when the pointer leaves both the button and the sheet. `view` is null off a maximize button.
    void updateMaximizeDwell(View* view);
    static int onMaximizeDwellTimer(void* data);
    // Present the size the drop will land on, so the drag is already the right
    // shape when it gets there.
    void retargetDragSize(MoveGrab& grab);
    void finishMove();
    // Move the window to the drag's target state. Best effort: the window may
    // refuse, and the drop places it by what it actually became.
    void applyDragTarget(const MoveGrab& grab);
    void finishTileMove();
    // `x`/`y` is where the drag left the window, captured before its state
    // changed.
    void finishFloatMove(int x, int y);
    void toggleDragTarget(uint32_t button);
    void processResize();
    void processResizeTile();
    [[nodiscard]] std::optional<uint32_t>
    clientPointerGrabButton(const View* view, wlr_seat_client* seatClient, uint32_t serial) const;
    [[nodiscard]] uint32_t floatResizeEdges(View* view) const;
    [[nodiscard]] uint32_t hoverResizeEdges(View* view) const;
    // True when this press completes a Mod+double-right-click with the
    // recorded one (same window, within the time window and pointer slop).
    [[nodiscard]] bool isModRightDoubleClick(uint32_t timeMsec, const View* view) const;
    // Record a Mod+right-click as the pair's first press.
    void recordModRightClick(uint32_t timeMsec, View* view);
    // Promote a deferred Mod+right resize to a real grab once the pointer is
    // about to leave the click's slop. Runs before the cursor moves so the grab
    // starts at the press-side position: beginResize derives its resize edges
    // and grab offsets from the pointer, and a jump-then-grab would propose the
    // wrong edges.
    void promotePendingModRightResize(double nextX, double nextY);
    // The resize edges a press point proposes (0 = none): thirds zones over the
    // presented box intersected with the usable area, minus the edges the
    // layout cannot resize. Shared with beginResize so a deferred grab and a
    // live one cannot drift apart.
    [[nodiscard]] uint32_t tiledResizeEdges(View* view, double x, double y) const;
    // A Mod+right click that resized nothing still reveals the focused tile,
    // since a grab focus skips the reveal.
    void revealClickedTile(View* view);
    void updateInteractiveCursor(View* under);
    void setCompositorCursor(const char* name);
    void restoreClientCursor();
    // True while a client owns an implicit pointer grab, which pins focus.
    [[nodiscard]] bool pointerFocusPinned() const;
    // The pointer would land on a different surface or position than the focused client last saw.
    [[nodiscard]] bool pointerContentsStale(const wlr_surface* surface, double sx, double sy) const;
    // Points the title bar hover (and the maximize dwell) at the frame part under the cursor.
    std::optional<SsdFrameHit> syncSsdHover(bool fade = true);
    void applyClientCursor();
    void handleClientCursorCommit();
    void captureXwaylandCursorImage(wlr_buffer* buffer);
    [[nodiscard]] std::optional<std::string> matchXwaylandCursor() const;
    void finishClientCursorFrame() const;
    void forgetClientCursor();
    static void onClientCursorOwnerDestroy(Cursor* self, void* data);
    static void onClientCursorDestroy(Cursor* self, void* data);
    static void onClientCursorClientCommit(Cursor* self, void* data);
    static void onClientCursorCommit(Cursor* self, void* data);
    void updateHideTimer();
    // Whether the cursor image stays off the outputs for now: it is hidden, or the large arrow stands in for it.
    [[nodiscard]] bool imageWithheld() const { return m_cursorHidden || m_largePointer.shown(); }
    // Puts back the image the compositor or the client last chose.
    void showImage();
    // Shows the pointer large while the mouse is shaken (input.cursor.shake_to_find). Called for every real motion.
    void followShake(uint32_t timeMsec);
    // Ends a shake at once, for input that needs the pointer as it is.
    void endShake();
    // Sends the pointer and its visibility to the cursor effect, only while one is active.
    void forwardEffectPointer();
    static int onHideTimer(void* data);
    void updateHotCorner();
    void cancelHotCorner();
    [[nodiscard]] const Keybind* hotCornerAction(size_t* index = nullptr) const;
    static int onHotCornerTimer(void* data);
    [[nodiscard]] bool tiledMoveDragActive() const;
    [[nodiscard]] Workspace* dataDragEdgeScrollTarget(double* speed) const;
    void updateDataDragEdgeScroll();
    void cancelDataDragEdgeScroll();
    static int onDataDragEdgeScrollTimer(void* data);
    // Moves the strip on by one frame; false once the scroll has ended.
    bool tickDataDragEdgeScroll(double nowMsec);
    void setActiveConstraint(wlr_pointer_constraint_v1* constraint);
    void updateConstraintForSurface(wlr_surface* surface);
    [[nodiscard]] bool constraintSurfaceActive() const;
    void warpToConstraintHint(wlr_pointer_constraint_v1* constraint);
    [[nodiscard]] bool confineDelta(double* dx, double* dy) const;
    // Surface-local units per layout unit in `surface`: above 1 for an X11 window drawn at native resolution.
    [[nodiscard]] double surfaceScale(wlr_surface* surface) const;
    [[nodiscard]] bool ruleConstraintApplies(View& view) const;
    [[nodiscard]] bool ruleConstraintEligible(View& view) const;
    void confineRuleDelta(double* dx, double* dy);
    TabletToolState* toolState(wlr_tablet_tool* tool);
    void setToolEmulating(TabletToolState* state, bool emulating);
    void processTabletMotion(uint32_t timeMsec, double oldX, double oldY, TabletToolState* state, wlr_tablet* tablet);

    // The glass rims' pointer glint: it comes in on the rulebook `fade` spring when the cursor shows and leaves on
    // `fade_out` when it hides, so a hiding cursor does not switch the rim light off in one frame.
    class GlassGlint final : public Animatable {
    public:
      explicit GlassGlint(Cursor& cursor);
      ~GlassGlint() override;
      GlassGlint(const GlassGlint&) = delete;
      GlassGlint& operator=(const GlassGlint&) = delete;

      // Fades toward the cursor's visibility, then puts the glint at the cursor on every output.
      void update();
      [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
      bool tickAnimations(double nowMsec) override;
      [[nodiscard]] bool hasActiveAnimations() const override { return m_strength.animating(); }
      [[nodiscard]] bool animatesOn(const Output* output) const override {
        return output != nullptr && m_strength.animating();
      }

    private:
      void apply() const;

      Cursor& m_cursor;
      AnimatedValue m_strength{1.0};
    };

    // The strip's edge scroll during a drag runs on the frame clock, so it is even at any refresh rate.
    class EdgeScroll final : public Animatable {
    public:
      explicit EdgeScroll(Cursor& cursor);
      ~EdgeScroll() override;
      EdgeScroll(const EdgeScroll&) = delete;
      EdgeScroll& operator=(const EdgeScroll&) = delete;

      [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Views; }
      bool tickAnimations(double nowMsec) override {
        return hasActiveAnimations() && m_cursor.tickDataDragEdgeScroll(nowMsec);
      }
      [[nodiscard]] bool hasActiveAnimations() const override;
      [[nodiscard]] bool animatesOn(const Output* output) const override;

    private:
      Cursor& m_cursor;
    };

    Server* m_server = nullptr;
    wlr_cursor* m_cursor = nullptr;
    wlr_xcursor_manager* m_xcursorManager = nullptr;
    wlr_xcursor_manager* m_activeXcursorManager = nullptr;
    std::string m_xcursorTheme;
    std::string m_activeXcursorName;
    [[nodiscard]] const char* effectiveXcursor(const char* name) const;
    int m_xcursorSize = 0;
    wlr_pointer_constraint_v1* m_activeConstraint = nullptr;
    // A stable map ID preserves keyboard escape when a focus-sensitive rule stops matching, without retaining a
    // View pointer across unmap. Reloading config retires the escape so disabled rules cannot affect native input.
    std::string m_ruleConfinementView;
    uint64_t m_ruleConfinementGeneration = 0;

    bool m_toplevelDrag = false;
    GrabState m_grab;
    bool m_grabMotionPending = false;
    struct WaitingMotion {
      uint32_t timeMsec;
      double oldX;
      double oldY;
    };
    std::optional<WaitingMotion> m_waitingMotion;
    uint64_t m_motionShownNs = 0;
    // Physical button that owns the current interactive pointer operation.
    uint32_t m_grabButton = 0;
    // Origin of the client-delivered press, tied to the implicit grab's serial so delayed move requests share its slop.
    struct ClientPointerPress {
      uint32_t button;
      uint32_t serial;
      uint32_t timeMsec;
      double x;
      double y;
    };
    std::optional<ClientPointerPress> m_clientPointerPress;
    // The latest such press, kept past its release: a move request may arrive after the button is up.
    std::optional<ClientPointerPress> m_lastClientPress;
    // A left press on a dsk_tracker_v1 drag region (fingers 0). The client gets the press; past kTrackerDragSlop px
    // along the tracker's axis the compositor claims the drag and the client gets a pointer leave.
    struct TrackerDrag {
      wlr_surface* surface = nullptr;
      double sx = 0.0;
      double sy = 0.0;
      double startX = 0.0;
      double startY = 0.0;
      bool horizontal = false;
      bool claimed = false;
    };
    std::optional<TrackerDrag> m_trackerDrag;
    // The touch counterpart: one touch point on a drag tracker; a claim sends the client a touch cancel.
    struct TrackerTouch {
      int32_t touchId = 0;
      TrackerDrag drag;
      double lastX = 0.0;
      double lastY = 0.0;
    };
    std::optional<TrackerTouch> m_trackerTouch;
    // The one touch point the overview takes as its left button: a tap clicks, travel drags a card. Its last point is
    // where an up (which carries none) releases.
    struct OverviewTouch {
      int32_t touchId = 0;
      double lastX = 0.0;
      double lastY = 0.0;
    };
    std::optional<OverviewTouch> m_overviewTouch;
    struct CloseHeldPress {
      uint32_t button = 0;
      bool released = false;
    };
    std::vector<CloseHeldPress> m_closeHeldPresses;
    struct CloseHeldTouch {
      int32_t touchId = 0;
      double lastX = 0.0;
      double lastY = 0.0;
      bool up = false;
    };
    std::optional<CloseHeldTouch> m_closeHeldTouch;
    void holdCloseButton(uint32_t button, bool pressed);
    void touchDown(uint32_t timeMsec, int32_t touchId, double lx, double ly);
    void touchUp(uint32_t timeMsec, int32_t touchId);
    static constexpr double kTrackerDragSlop = 8.0;
    // Returns true when the tracker drag owns this motion.
    bool processTrackerDragMotion(uint32_t timeMsec, double oldX, double oldY);
    bool handleTrackerTouchMotion(uint32_t timeMsec, double lx, double ly);
    // Last layout output under the pointer; crossing heads updates seat focus like workspace switch.
    wlr_output* m_pointerOutput = nullptr;
    double m_wheelAccum[2]{};
    std::unique_ptr<FingerScroll> m_fingerScroll;
    std::array<FingerScrollRemainder, 2> m_fingerRemainder; // vertical, horizontal
    // Sends an axis event to the app under the pointer, a finger's at the speed of every app.
    void sendAxis(const wlr_pointer_axis_event& event, bool isVertical);
    // Presses consumed by config binds or ignored during an interactive move;
    // their release is swallowed too, even if the grab ended first.
    std::vector<uint32_t> m_swallowedButtons;
    // Whoever took the press: a client, a grab or the overview. Two mice can hold the same button.
    struct HeldButton {
      const wlr_input_device* device;
      uint32_t button;
      bool operator==(const HeldButton&) const = default;
    };
    std::vector<HeldButton> m_heldButtons;
    // Release actions of mouse binds whose button is still down, by button code.
    std::unordered_map<uint32_t, Keybind> m_releaseBinds;
    void endReleaseBinds();
    // Previous Mod+right-click, for the double-click that toggles maximize.
    struct ModRightClick {
      uint32_t timeMsec = 0;
      double x = 0;
      double y = 0;
      Ref<View> view;
    };
    ModRightClick m_lastModRightClick;
    struct TitleBarClick {
      uint32_t timeMsec = 0;
      double x = 0;
      double y = 0;
      Ref<View> view;
    } m_lastTitleBarClick;
    struct SsdButtonPress {
      Ref<View> view;
      SsdFramePart part = SsdFramePart::None;
    } m_ssdButtonPress;
    Ref<View> m_ssdHoverView;
    std::vector<std::unique_ptr<TabletToolState>> m_tools;
    bool m_hoverFocusInvalidated = false;
    // The window the pointer was over at the last hover decision. Sloppy hover refreshes only when another window is
    // under the pointer now.
    Ref<View> m_hoverView;
    SceneRefocus m_sceneRefocus = SceneRefocus::Idle;
    wl_event_source* m_sceneRefocusIdle = nullptr;
    wl_event_source* m_hitRefreshIdle = nullptr;
    bool m_compositorOwnsCursor = false;
    bool m_cursorHidden = false;
    // Set while processButton handles a button from a touchpad.
    bool m_buttonFromTouchpad = false;
    // Set while processButton handles the left button a pen tip stands in for.
    bool m_buttonFromPen = false;
    // The TextFieldTap id of the press under way; empty when the shell asked for no such tap.
    std::optional<int32_t> m_tapPress;
    bool m_launchBusy = false;
    std::string m_compositorCursorName;
    // What the focused client last asked the cursor to be, replayed when a
    // compositor override ends. Wayland scopes a cursor to the pointer focus,
    // so this is forgotten when focus moves to another client.
    bool m_clientCursorKnown = false;
    wl_client* m_clientCursorOwner = nullptr;
    // Set for a client cursor surface, empty for a cursor-shape name. A known
    // client cursor with neither is the client hiding the cursor.
    wlr_surface* m_clientCursorSurface = nullptr;
    int32_t m_clientCursorHotspotX = 0;
    int32_t m_clientCursorHotspotY = 0;
    std::string m_clientCursorShape;
    bool m_clientCursorFromXwayland = false;
    std::vector<uint8_t> m_clientCursorPixels;
    uint32_t m_clientCursorImageWidth = 0;
    uint32_t m_clientCursorImageHeight = 0;
    wl_event_source* m_hideTimer = nullptr;
    // Motion only stamps the time; the timer is armed once and re-armed for the rest when it fires early.
    std::chrono::steady_clock::time_point m_lastActivity;
    int m_hideArmedMs = 0;
    wl_event_source* m_hotCornerTimer = nullptr;
    wl_event_source* m_snapDwellTimer = nullptr;
    bool m_snapDwellArmed = false; // skips a disarm syscall per motion
    wl_event_source* m_maximizeDwellTimer = nullptr;
    Ref<View> m_maximizeDwellView;
    bool m_flyoutFromHover = false;
    wl_event_source* m_dataDragEdgeScrollTimer = nullptr;
    Workspace* m_dataDragEdgeScrollWorkspace = nullptr;
    Output* m_dataDragEdgeScrollOutput = nullptr;
    double m_dataDragEdgeScrollSpeed = 0; // px per second
    // The frame clock at the last step, ms; empty before the first.
    std::optional<double> m_dataDragEdgeScrollLastMsec;
    bool m_dataDragEdgeScrollPending = false; // waits out the configured delay
    bool m_hotCornerPending = false;
    bool m_hotCornerTriggered = false;
    size_t m_hotCornerIndex = 4;

    Listener m_motion;
    Listener m_motionAbsolute;
    Listener m_button;
    Listener m_axis;
    Listener m_frame;
    Listener m_constraintDestroy;
    Listener m_touchDown;
    Listener m_touchUp;
    Listener m_touchMotion;
    Listener m_touchCancel;
    Listener m_touchFrame;
    Listener m_tabletToolAxis;
    Listener m_tabletToolProximity;
    Listener m_tabletToolTip;
    Listener m_tabletToolButton;
    Listener m_clientCursorOwnerDestroy;
    Listener m_clientCursorDestroy;
    Listener m_clientCursorClientCommit;
    Listener m_clientCursorCommit;
    GlassGlint m_glassGlint{*this};
    PointerShake m_shake;
    LargePointer m_largePointer;
    EdgeScroll m_edgeScroll{*this};
  };

} // namespace andromeda
