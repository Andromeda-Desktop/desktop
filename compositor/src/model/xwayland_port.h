#pragma once

#include "model/xwayland_region.h"

#include <pixman.h>
#include <wayland-server-core.h>

struct wlr_output;
struct wlr_surface;
struct wlr_xwayland_surface;
struct wlr_xwayland_surface_configure_event;

namespace andromeda {

  // What an X11 window asks of the X server it lives on. Xwayland implements it; the calls are direct.
  class XwaylandPort {
  public:
    XwaylandPort(const XwaylandPort&) = delete;
    XwaylandPort& operator=(const XwaylandPort&) = delete;

    // The X screen is at physical size, and only games that cover their output are drawn that way.
    [[nodiscard]] virtual bool gamesOnly() const = 0;
    // The region of `output`. Without one, the output nearest the layout point stands in.
    [[nodiscard]] virtual XwaylandRegion region(const wlr_output* output, int layoutX, int layoutY) const = 0;
    // The region of the output at, or else nearest to, an X point.
    [[nodiscard]] virtual XwaylandRegion regionAtX(int x, int y) const = 0;
    // The mapping at an X point for a window that is no game covering its output.
    [[nodiscard]] virtual XwaylandRegion ordinaryRegionAtX(int x, int y) const = 0;
    // Bounding shape in X surface-local coordinates. NULL means unshaped; an empty region cuts all pixels away.
    // A new surface remains empty until its initial asynchronous query completes.
    [[nodiscard]] virtual const pixman_region32_t* surfaceShape(wlr_surface* surface) const = 0;
    // Emits wlr_surface* after a bounding-shape query or removal changes its rendering mask.
    [[nodiscard]] virtual wl_signal* shapeChanged() const = 0;
    // Whether the window lists _NET_WM_PING in WM_PROTOCOLS; EWMH allows a ping only then.
    [[nodiscard]] virtual bool supportsPing(const wlr_xwayland_surface* xsurface) const = 0;

    // With `xwayland_native_resolution = "games"`, a game or a game launcher opened a window: from now on X11 clients
    // see the physical resolution, so a game finds it when it reads the display modes. It stays until Xwayland exits,
    // since a game may come back to the modes it read.
    virtual void noteGameWindow() = 0;
    // Every wlr_xwayland_surface_activate call goes through here so the XWM focus record can be mirrored: wlroots
    // parks X core focus at PointerRoot when the record is retired, and keeps the record private.
    virtual void activateSurface(wlr_xwayland_surface* xsurface, bool activated) = 0;
    // Configure the window as the client asked; fields the request leaves out keep their current value.
    virtual void
    grantConfigureRequest(wlr_xwayland_surface* xsurface, const wlr_xwayland_surface_configure_event* event) = 0;
    // Disconnect the owning X11 client and destroy its resources, including windows retained after client exit.
    [[nodiscard]] virtual bool killClient(const wlr_xwayland_surface* xsurface) = 0;

  protected:
    XwaylandPort() = default;
    ~XwaylandPort() = default;
  };

  // Stands in while no X server exists: it knows no window, and X coordinates are layout coordinates.
  [[nodiscard]] XwaylandPort& noXwayland();

} // namespace andromeda
