#pragma once

#include "util/listener.h"
#include "util/tracked.h"

#include <cstdint>
#include <vector>

struct wl_client;
struct wl_resource;
struct wlr_surface;

namespace andromeda {

  struct PolicyContext;
  class View;

  // dsk_area_scroller_v1: wheel steps to the window under a point, past the user's pointer. At most one object scrolls.
  class AreaScroller {
  public:
    explicit AreaScroller(const PolicyContext& context);
    ~AreaScroller();
    AreaScroller(const AreaScroller&) = delete;
    AreaScroller& operator=(const AreaScroller&) = delete;

    // x and y are logical coordinates of `output`. Without `allowed` the object does nothing.
    void create(wl_client* client, uint32_t id, wl_resource* output, int32_t x, int32_t y, bool allowed);
    // The seat is about to enter `surface`: a client never has two of its surfaces entered.
    void beforePointerEnter(wlr_surface* surface);
    // The seat's focus is cleared for this object, so a change of the scene must not give it back.
    [[nodiscard]] bool holdsFocus() const { return m_taken; }
    void viewHidden(const View* view);
    // Sends gone to the object that scrolls.
    void end();

  private:
    struct Position {
      double x = 0;
      double y = 0;
    };

    static void handleDestroy(wl_client* client, wl_resource* resource);
    static void handleStep(wl_client* client, wl_resource* resource, int32_t notches);
    static void handleResourceDestroyed(wl_resource* resource);

    void step(int32_t notches);
    // The steps cannot go where a real wheel could not, or where the user holds the pointer.
    [[nodiscard]] bool blocked() const;
    // Gives the surface's client a pointer on it; false when that would break a held button.
    [[nodiscard]] bool reach(wlr_surface* surface, double sx, double sy);
    void send(wlr_surface* surface, int32_t notches) const;
    void enter(wlr_surface* surface, double sx, double sy);
    void leave();
    // Ends the scrolling and leaves the object inert.
    void stop();

    const PolicyContext& m_context;
    wl_resource* m_active = nullptr;
    std::vector<wl_resource*> m_resources;
    Ref<View> m_view;
    // The point, in layout coordinates.
    Position m_point;
    // The surface this object entered behind the seat's back, and the wl_pointers that got the enter.
    wlr_surface* m_entered = nullptr;
    std::vector<wl_resource*> m_pointers;
    Position m_local;
    Listener m_enteredDestroyed;
    bool m_taken = false;
  };

} // namespace andromeda
