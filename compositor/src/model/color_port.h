#pragma once

struct wlr_image_description_v1_data;
struct wlr_scene;
struct wlr_scene_buffer;
struct wlr_surface;

namespace andromeda {

  // The colours clients describe for their surfaces, as windows and outputs need them. ColorManager implements it; the
  // calls are direct.
  class ColorPort {
  public:
    ColorPort(const ColorPort&) = delete;
    ColorPort& operator=(const ColorPort&) = delete;

    // The first description in the tree of `surface` that asks for an HDR output; null without one.
    [[nodiscard]] virtual const wlr_image_description_v1_data*
    surfaceTreeHdrDescription(wlr_surface* surface) const = 0;
    // Register before adding surfaces. Scene destruction removes the registration.
    [[nodiscard]] virtual bool registerScene(wlr_scene* scene) = 0;
    virtual void applySurfaceDescriptionToBuffer(wlr_surface* surface, wlr_scene_buffer* buffer) const = 0;
    // An output's colours, or the outputs a surface is on, changed.
    virtual void updatePreferredDescriptions() = 0;

  protected:
    ColorPort() = default;
    ~ColorPort() = default;
  };

  // Stands in where the renderer has no colour management: no surface has a description.
  [[nodiscard]] ColorPort& noColor();

} // namespace andromeda
