#pragma once

#include "model/xwayland_port.h"

namespace andromeda {

  class XwaylandWindow;

  // What the parts below Xwayland ask of it.
  class XwaylandPart : public XwaylandPort {
  public:
    // Called by a window whose X11 surface was destroyed; deletes it.
    virtual void forget(XwaylandWindow* window) = 0;
    // The mapping for a pointer an X11 client moves in X coordinates: those of the window that has the keyboard.
    [[nodiscard]] virtual XwaylandRegion pointerRegion(const XwaylandRegion& region) const = 0;
    // X pixels per layout unit in `surface`: the scale its X11 window is drawn at. 1 for every other surface.
    [[nodiscard]] virtual double surfaceScale(wlr_surface* surface) const = 0;
    // An Xwayland surface just yielded the keyboard, to a native Wayland client or to nothing. Clear both X focus
    // channels after the Wayland enter has reached the client, so a native client holds keyboard focus first.
    virtual void scheduleFocusClear() = 0;

  protected:
    XwaylandPart() = default;
    ~XwaylandPart() = default;
  };

} // namespace andromeda
