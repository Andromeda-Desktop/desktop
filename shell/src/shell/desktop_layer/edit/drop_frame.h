#pragma once

#include "render/animation/animation_manager.h"
#include "wayland/layer_surface.h"
#include "widgets/widget_grid.h"

#include <array>
#include <memory>

class Box;
class Image;
class Node;
class RenderContext;
class Renderer;
class WaylandConnection;
struct wl_output;

namespace desktop_edit {

  // The dashed place a dragged widget would take, as nodes of a scene.
  class DropFrame {
  public:
    void create(Node& parent);
    void show(Renderer& renderer, const desktop_widgets::WidgetBox& box, float scale);
    void hide();
    // As large as the place, visible while it shows.
    [[nodiscard]] const Node* node() const noexcept;

  private:
    Box* m_fill = nullptr;
    Image* m_frame = nullptr;
    // The raster's size and density.
    std::array<int, 3> m_key{};
  };

  // The same on the bare desktop, on a surface of its own that takes no input: outside edit mode no surface lies over
  // the widgets.
  class DropFrameSurface {
  public:
    DropFrameSurface(WaylandConnection& wayland, RenderContext& renderContext);
    ~DropFrameSurface();

    // `box` in the output's logical px. From one place to the next on an output it glides.
    void show(wl_output* output, const desktop_widgets::WidgetBox& box, float scale);
    void hide();

  private:
    WaylandConnection& m_wayland;
    RenderContext& m_renderContext;
    wl_output* m_output = nullptr;
    desktop_widgets::WidgetBox m_box;
    float m_scale = 1.0F;
    // Destroyed in reverse order: the scene before the animations, the surface last.
    std::unique_ptr<LayerSurface> m_surface;
    AnimationManager m_animations;
    std::unique_ptr<Node> m_root;
    DropFrame m_place;
  };

} // namespace desktop_edit
