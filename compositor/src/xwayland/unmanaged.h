#pragma once

#include "chrome/popup_motion.h"
#include "core/animation.h"
#include "util/scene_node_ref.h"

#include <wayland-server-core.h>

struct wlr_scene_tree;
struct wlr_xwayland_surface;
struct wlr_xwayland_surface_configure_event;

namespace andromeda {

  struct PolicyContext;

  // An X11 context menu, tooltip, combo dropdown, or drag icon, override-redirect or typed as one. The X client
  // positions it in layout coordinates and the compositor only shows it there, above every window. Its scene node
  // carries no view tag, so pointer hit tests find the surface without a view.
  class XwaylandUnmanaged : public Animatable {
  public:
    // `xsurface` must be associated with a wl_surface.
    XwaylandUnmanaged(const PolicyContext& context, wlr_xwayland_surface* xsurface);
    ~XwaylandUnmanaged() override;

    XwaylandUnmanaged(const XwaylandUnmanaged&) = delete;
    XwaylandUnmanaged& operator=(const XwaylandUnmanaged&) = delete;

    // Places the window where its X geometry says, in layout coordinates, and draws it at the scale of the output
    // there.
    void syncPosition();
    // X pixels per layout unit in the window's surface.
    [[nodiscard]] double scale() const { return m_scale; }

    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    [[nodiscard]] bool hasActiveAnimations() const override { return m_motion.animating(); }
    [[nodiscard]] bool animatesOn(const Output* output) const override;

  private:
    static void onMap(wl_listener* listener, void* data);
    static void onUnmap(wl_listener* listener, void* data);
    static void onSetGeometry(wl_listener* listener, void* data);
    static void onRequestConfigure(wl_listener* listener, void* data);
    static void onCommit(wl_listener* listener, void* data);
    static void onShapeChanged(wl_listener* listener, void* data);
    void handleMap();
    void handleUnmap();
    void handleSetGeometry();
    void handleRequestConfigure(const wlr_xwayland_surface_configure_event* event);
    void updateShape();
    [[nodiscard]] PopupPlace place() const;
    [[nodiscard]] Output* output() const;
    // Hand the keyboard back to the activated view when this window holds it.
    void releaseKeyboard();

    const PolicyContext& m_context;
    wlr_xwayland_surface* m_xsurface = nullptr;
    wlr_scene_tree* m_tree = nullptr;
    SceneNodeRef<wlr_scene_tree> m_surfaces;
    double m_scale = 1.0;
    PopupMotion m_motion;
    // The pointer when the window mapped, in layout coordinates: X11 names no anchor.
    double m_anchorX = 0.0;
    double m_anchorY = 0.0;
    wl_listener m_map{};
    wl_listener m_unmap{};
    wl_listener m_setGeometry{};
    wl_listener m_requestConfigure{};
    wl_listener m_commit{};
    wl_listener m_shapeChanged{};
  };

} // namespace andromeda
