#pragma once

#include <functional>

struct dsk_area_scroller_v1;
struct dsk_area_scroller_v1_listener;

namespace capture {

  // dsk_area_scroller_v1: wheel steps to the window under a point, for as long as this lives.
  class AreaScroller {
  public:
    // `gone` runs from the Wayland dispatch: it must not destroy this.
    AreaScroller(dsk_area_scroller_v1* scroller, std::function<void()> gone);
    ~AreaScroller();
    AreaScroller(const AreaScroller&) = delete;
    AreaScroller& operator=(const AreaScroller&) = delete;

    // Wheel notches, down when positive.
    void step(int notches);
    // There is nothing to scroll any more.
    [[nodiscard]] bool isGone() const noexcept { return m_isGone; }

  private:
    static const dsk_area_scroller_v1_listener kListener;

    dsk_area_scroller_v1* m_scroller;
    std::function<void()> m_gone;
    bool m_isGone = false;
  };

} // namespace capture
