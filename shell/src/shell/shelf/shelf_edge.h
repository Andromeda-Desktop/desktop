#pragma once

#include "compositors/shell_wayland_connection.h"
#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "wayland/glass_surface.h"
#include "wayland/layer_surface.h"

#include <functional>

class Box;
class ConfigService;
class Label;
class InputArea;
class Glyph;
class Renderer;
class DragIconSurface;

namespace shelf {
  class Store;
  // What the Shelf does with the dock; `app/` sets all three.
  struct DockHooks {
    // Gives the dock the held files to draw, or takes them back with nullptr; the function runs when the dock's
    // visibility changed.
    std::function<void(Store*, std::function<void()>)> setShelf;
    std::function<void()> shelfChanged;
    std::function<bool(wl_output*)> visibleOn;
  };
  // One surface at a time, even when a client crosses outputs or the dock auto-hides during a drag.
  class Edge {
  public:
    Edge(Store&, ShellWaylandConnection&, ConfigService&, RenderContext&, std::function<bool(wl_output*)> dockVisibleOn);
    ~Edge();
    void drag(const ShellWaylandConnection::ShelfDrag&);
    void sync();
    bool pointer(const PointerEvent&);
  private:
    void show(const WaylandOutput&, bool right, bool pill, std::uint32_t id);
    void reset();
    void prepare();
    void prepareTab(Renderer&, float w, float h, bool first);
    void arm(bool);
    void landed();
    void retreat();
    void dismissPill();
    void dragOut();
    // Parked: the pill slides out of the edge tab (true) or tucks back into it (false).
    void peek(bool);
    // Shows the hover hint of `area` on the pill, or hides it (nullptr).
    void hint(InputArea* area);
    float scale() const;
    void moveTo(int top);
    static void moveSynced(void* data, wl_callback* callback, std::uint32_t);
    Store& m_store;
    ShellWaylandConnection& m_wayland;
    ConfigService& m_config;
    RenderContext& m_context;
    std::function<bool(wl_output*)> m_dockVisibleOn;
    std::unique_ptr<LayerSurface> m_surface;
    GlassSurface m_glass;
    AnimationManager m_motion;
    Signal<>::ScopedConnection m_tone;
    AnimationManager::Id m_morph = 0;
    Timer m_delay;
    Timer m_hover;
    std::unique_ptr<Node> m_root;
    Box* m_card = nullptr;
    Box* m_slot = nullptr;
    Label* m_caption = nullptr;
    Box* m_badge = nullptr;
    InputArea* m_dismiss = nullptr;
    InputArea* m_tip = nullptr;
    InputArea* m_tipShown = nullptr;
    Glyph* m_dismissGlyph = nullptr;
    Node* m_face = nullptr;
    std::vector<std::string> m_previews;
    ShellWaylandConnection::ShelfDrag m_location;
    wl_output* m_output = nullptr;
    std::string m_connector;
    float m_scale = 1.0F, m_growth = 0.0F;
    int m_inset = 0, m_top = 0, m_left = 0, m_range = 0;
    double m_pressX = 0.0, m_pressY = 0.0;
    std::uint32_t m_pressSerial = 0;
    std::unique_ptr<DragIconSurface> m_icon;
    // Pointer events are local to where the compositor has the pill: m_shownTop until the sync after a move returns.
    int m_shownTop = 0, m_wantTop = 0;
    wl_callback* m_moveSync = nullptr;
    // m_pill: the parked surface; m_tab: it is the collapsed edge tab; m_peek: the pill is wanted out.
    bool m_pill = false, m_tab = false, m_peek = false, m_right = false, m_pressed = false, m_moved = false;
    bool m_pillDismissed = false, m_dismissPressed = false;
    bool m_armed = false, m_pending = false, m_receipt = false, m_closing = false;
    std::uint32_t m_id = 0;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
    std::shared_ptr<int> m_life = std::make_shared<int>(0);
  };
}
