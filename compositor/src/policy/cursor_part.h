#pragma once

#include "model/pointer_port.h"

#include <cstdint>

struct wlr_cursor;
struct wlr_xcursor_manager;

namespace andromeda {

  // What the parts below Cursor ask of it.
  class CursorPart : public PointerPort {
  public:
    [[nodiscard]] virtual wlr_cursor* wlr() const = 0;
    // A client holds the pointer still and reads raw motion.
    [[nodiscard]] virtual bool pointerLocked() const = 0;
    // A client holds the pointer still or keeps it in a region.
    [[nodiscard]] virtual bool pointerConstrained() const = 0;
    // Re-resolve pointer focus against the surface under the cursor.
    virtual void refreshPointerFocus() = 0;
    [[nodiscard]] virtual wlr_xcursor_manager* xcursorManager() const = 0;
    // Discard partial notches when compositor-owned wheel input changes context.
    virtual void resetWheelAccumulation() = 0;
    // Data-device drags can scroll a scrolling workspace while held at its
    // primary-axis edge. Seat owns the drag lifecycle; Cursor owns its pointer
    // position and timer-driven motion.
    virtual void beginToplevelDrag(View* view, int x, int y, bool tileOnDrop) = 0;
    virtual void finishToplevelDrag(bool place) = 0;

    virtual void hideCursor() = 0;
    // A layout-mode reload can replace the layout that owns a tiled resize.
    virtual void cancelStaleTiledResize() = 0;
    // A fullscreen game that has the focus and asked for the mouse gets it, also when the pointer rests on another
    // display: focus that came from the keyboard brings the pointer along. Any other window leaves the pointer alone.
    virtual void bringPointerToGame(View& view) = 0;
    virtual void cancelSceneRefocus() = 0;
    // A keyboard escape from confinement must wait for an actual pointer re-entry before hover can refocus it.
    virtual void releaseRuleConfinement(View& view) = 0;
    // Compositor-owned cursor override for grabs the Cursor does not track
    // (overview drag). nullptr restores the client cursor.
    virtual void overrideCursor(const char* name) = 0;
    // Presses and one touch point that arrive while the overview zooms back in wait for the close to land, then reach
    // what is under the pointer or finger at that moment. A press released during the close arrives as a click.
    virtual void deliverCloseHeldInput() = 0;
    virtual void dropCloseHeldInput() = 0;

    virtual void clearPointerFocus() = 0;
    // Clear pointer focus even while a client holds a button: a session lock
    // takes the seat away entirely, and a tablet handing a stroke back to
    // tablet-v2 must not leave the surface receiving doubled input.
    virtual void clearPointerFocusOverridingGrab() = 0;

  protected:
    CursorPart() = default;
    ~CursorPart() = default;
  };

} // namespace andromeda
