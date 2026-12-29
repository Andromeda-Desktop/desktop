#pragma once

#include <optional>

struct pixman_region32;
struct wlr_box;
struct wlr_scene_layer_surface_v1;
struct wlr_surface;
struct wlr_xdg_popup;

namespace andromeda {

  class Output;
  class RoleInks;
  struct SurfaceBlurOptions;

  // What windows and popups ask of the layer surface under them. LayerSurface implements it, and
  // wlr_layer_surface_v1::data holds the address of this base while the layer surface lives.
  class LayerHost {
  public:
    LayerHost(const LayerHost&) = delete;
    LayerHost& operator=(const LayerHost&) = delete;

    // Resolve a layer owner through subsurfaces and nested XDG popups.
    [[nodiscard]] static LayerHost* fromSurface(wlr_surface* surface);
    // A box local to a layer surface in layout coordinates; nullopt for an empty box or a surface that is no layer.
    [[nodiscard]] static std::optional<wlr_box> boxToLayout(wlr_surface* surface, const wlr_box& box);

    [[nodiscard]] virtual Output* output() const = 0;
    [[nodiscard]] virtual wlr_scene_layer_surface_v1* scene() const = 0;
    [[nodiscard]] virtual bool acceptsKeyboard() const = 0;
    [[nodiscard]] virtual const RoleInks& inks() const = 0;
    [[nodiscard]] virtual SurfaceBlurOptions popupBlurOptions() const = 0;
    // The ext-background-effect blur region a client set on `surface` (one of its popups), or null.
    [[nodiscard]] virtual const pixman_region32* clientBlurRegion(wlr_surface* surface) const = 0;
    // A grabbing xdg_popup of this layer mapped. wlroots routes the grab's keys to the seat's focused surface and
    // never moves focus itself, so an on-demand layer that does not hold the keyboard yet takes it here.
    virtual void focusForPopupGrab() = 0;
    virtual void unconstrainPopup(wlr_xdg_popup* popup) = 0;

  protected:
    LayerHost() = default;
    ~LayerHost() = default;
  };

} // namespace andromeda
