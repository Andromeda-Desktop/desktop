#pragma once

#include "compositors/shell_wayland_connection.h"
#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "wayland/glass_surface.h"
#include "wayland/layer_surface.h"

class Dock;
class Box;
class ConfigService;
class Label;
class InputArea;
class Glyph;

namespace shelf {
  class Store;
  // One surface at a time, even when a client crosses outputs or the dock auto-hides during a drag.
  class Edge {
  public:
    Edge(Store&, ShellWaylandConnection&, ConfigService&, RenderContext&, Dock&);
    ~Edge();
    void drag(const ShellWaylandConnection::ShelfDrag&);
    void sync();
    bool pointer(const PointerEvent&);
  private:
    void show(const WaylandOutput&, bool right, bool pill, std::uint32_t id);
    void reset();
    void prepare();
    void arm(bool);
    void landed();
    void retreat();
    void dismissPill();
    float scale() const;
    void moveTo(int top);
    static void moveSynced(void* data, wl_callback* callback, std::uint32_t);
    Store& m_store;
    ShellWaylandConnection& m_wayland;
    ConfigService& m_config;
    RenderContext& m_context;
    Dock& m_dock;
    std::unique_ptr<LayerSurface> m_surface;
    GlassSurface m_glass;
    AnimationManager m_motion;
    Signal<>::ScopedConnection m_tone;
    AnimationManager::Id m_morph = 0;
    Timer m_delay;
    std::unique_ptr<Node> m_root;
    Box* m_card = nullptr;
    Box* m_slot = nullptr;
    Label* m_caption = nullptr;
    InputArea* m_dismiss = nullptr;
    Glyph* m_dismissGlyph = nullptr;
    Node* m_face = nullptr;
    std::vector<std::string> m_previews;
    ShellWaylandConnection::ShelfDrag m_location;
    wl_output* m_output = nullptr;
    std::string m_connector;
    float m_scale = 1.0F, m_growth = 0.0F;
    int m_inset = 0, m_top = 0, m_left = 0, m_range = 0;
    double m_pressY = 0.0;
    // Pointer events are local to where the compositor has the pill: m_shownTop until the sync after a move returns.
    int m_shownTop = 0, m_wantTop = 0;
    wl_callback* m_moveSync = nullptr;
    bool m_pill = false, m_right = false, m_pressed = false, m_moved = false;
    bool m_pillDismissed = false, m_dismissPressed = false;
    bool m_armed = false, m_pending = false, m_receipt = false, m_closing = false;
    std::uint32_t m_id = 0;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };
}
