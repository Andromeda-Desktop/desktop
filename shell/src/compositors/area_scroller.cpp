#include "compositors/area_scroller.h"

#include "desktop-unstable-v1-client-protocol.h"

#include <utility>

namespace capture {

  const dsk_area_scroller_v1_listener AreaScroller::kListener = {
      .gone = [](void* data, dsk_area_scroller_v1*) {
        auto* self = static_cast<AreaScroller*>(data);
        self->m_isGone = true;
        self->m_gone();
      },
  };

  AreaScroller::AreaScroller(dsk_area_scroller_v1* scroller, std::function<void()> gone)
      : m_scroller(scroller), m_gone(std::move(gone)) {
    dsk_area_scroller_v1_add_listener(m_scroller, &kListener, this);
  }

  AreaScroller::~AreaScroller() { dsk_area_scroller_v1_destroy(m_scroller); }

  void AreaScroller::step(int notches) { dsk_area_scroller_v1_step(m_scroller, notches); }

} // namespace capture
