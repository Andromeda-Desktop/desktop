#pragma once

#include <cstdint>
#include <optional>

struct wlr_seat_client;
struct wlr_surface;
struct wlr_xdg_toplevel;

namespace andromeda {

  class Output;
  class View;
  class Workspace;

  struct PointerPosition {
    double x = 0;
    double y = 0;
  };

  // What windows, screens and workspaces ask of the pointer and tell it. Cursor implements it; the calls are direct, so
  // an answer holds for the moment of the call.
  class PointerPort {
  public:
    PointerPort(const PointerPort&) = delete;
    PointerPort& operator=(const PointerPort&) = delete;

    // In layout coordinates; empty while no pointer exists.
    [[nodiscard]] virtual std::optional<PointerPosition> position() const = 0;
    [[nodiscard]] virtual bool visible() const = 0;
    // No interactive move or resize holds the pointer.
    [[nodiscard]] virtual bool isPassthrough() const = 0;
    // True while `view` is under an interactive move and spans outputs
    // unclipped. Layout code must not re-clip it during the drag.
    [[nodiscard]] virtual bool isDraggingView(const View* view) const = 0;
    // Pending presses do not own geometry until they become an actual resize.
    [[nodiscard]] virtual bool isResizingView(const View* view) const = 0;
    // A tiled resize updates every view in its workspace without size
    // animations trailing the pointer.
    [[nodiscard]] virtual bool isResizingWorkspace(const Workspace* workspace) const = 0;
    // The window a data drag carries, or null.
    [[nodiscard]] virtual View* toplevelDragView() const = 0;
    // The surface clients see the pointer on, or null.
    [[nodiscard]] virtual wlr_surface* pointedSurface() const = 0;
    // A data drag carries `toplevel`, mapped or not.
    [[nodiscard]] virtual bool dataDragCarries(const wlr_xdg_toplevel* toplevel) const = 0;
    virtual void viewMapped(View* view, bool tileOnDrop) = 0;
    virtual void viewUnmapped(View* view) = 0;
    // True when the grab holds `view` or layout state of its workspace, so unmapping `view` must end the grab. A grab
    // on another window and workspace (a floating resize, a move elsewhere) goes on.
    [[nodiscard]] virtual bool grabDependsOn(const View* view) const = 0;

    // A null seat client is an X11 move/resize request, which carries no serial.
    virtual void beginClientMove(View* view, wlr_seat_client* seatClient, uint32_t serial) = 0;
    virtual void beginClientResize(View* view, wlr_seat_client* seatClient, uint32_t serial, uint32_t edges) = 0;
    // Ends the interactive move or resize.
    virtual void resetMode() = 0;
    // Presents the dragged window after its size on screen changed, with the pointer's grip on it unchanged.
    virtual void followGrabbedSize() = 0;
    // Applies pointer motion a tiled resize on this workspace deferred while its last step waited for clients.
    virtual void resumeTiledResize(const Workspace* workspace) = 0;
    // Lets the pointer's newest position take effect, on what it holds or on what lies under it: call it before a frame
    // and before any other input.
    virtual void flushMotion() = 0;
    // The app's process opened a window: its scrolling is measured before a finger reaches it.
    virtual void windowOpened(View& view) = 0;
    // Warp to the visible logical center of a view after flushing any pending tiled arrangement. The explicit focus
    // choice is preserved while the cursor crosses other surfaces on its way there.
    virtual bool warpToView(View& view) = 0;
    // Shows the current image again, so an output that drew it in software can move it back to its hardware plane.
    virtual void restorePlane() = 0;
    // Re-resolve what lies under a stationary cursor on `output` once its content has settled, so the client under it
    // sees the pointer where it is drawn.
    // False while content under the pointer still moves: the caller asks again on a later frame.
    virtual bool refreshPointerContents(const Output* output) = 0;
    virtual void clearConstraint() = 0;
    // A logical focus change can leave the pointer over a different window without crossing a scene boundary. Let the
    // next eligible pointer or tablet hover re-evaluate focus once.
    virtual void invalidateHoverFocus() = 0;
    // With follows_mouse = "always", focus the window under a stationary pointer once the scene settles after a change
    // nobody aimed at a window: a workspace switch, a close, a layout command. Any later focus choice cancels it.
    virtual void refocusAfterSceneChange() = 0;
    // Under sloppy and always: the window under a still pointer takes focus once the switch settles.
    virtual void refocusAfterWorkspaceSwitch() = 0;
    // A waiting refocus runs again: an arrange that moves nothing draws no frame to retry it.
    virtual void resumeSceneRefocus() = 0;

  protected:
    PointerPort() = default;
    ~PointerPort() = default;
  };

  // Stands in while no pointer exists: it holds nothing and ignores every request.
  [[nodiscard]] PointerPort& noPointer();

} // namespace andromeda
