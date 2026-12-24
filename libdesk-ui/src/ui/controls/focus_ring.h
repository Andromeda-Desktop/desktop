#pragma once

#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "ui/controls/box.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <memory>
#include <utility>

// The focus ring of a control (rulebook 11): 2 px accent, 2 px outside the shape, only while the control has the focus
// and the last input came from the keyboard. Call sync() when the focus or InputDispatcher::focusVisible() changes
// (InputArea::setOnFocusVisibleChange) and after every layout.
class FocusRing {
public:
  // The shape inside the ring, in the owner's coordinates.
  struct Shape {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
    float radius = 0.0F;
  };

  [[nodiscard]] static bool wanted(const InputArea* area) noexcept {
    return area != nullptr && area->focused() && InputDispatcher::focusVisible();
  }

  void sync(Node& owner, bool on, const Shape& shape) {
    if (m_ring == nullptr) {
      if (!on) {
        return;
      }
      auto ring = std::make_unique<Box>();
      ring->setParticipatesInLayout(false);
      ring->setHitTestVisible(false);
      ring->setFill(clearColorSpec());
      ring->setBorder(focusRingColorSpec(), Style::focusRingWidth);
      m_ring = static_cast<Box*>(owner.addChild(std::move(ring)));
    }
    m_ring->setVisible(on);
    if (!on) {
      return;
    }
    const float out = Style::focusRingGap + Style::focusRingWidth;
    m_ring->setPosition(shape.x - out, shape.y - out);
    m_ring->setFrameSize(shape.width + 2.0F * out, shape.height + 2.0F * out);
    m_ring->setRadius(shape.radius + out);
  }

  // Takes the ring out of `owner`, the node it was last synced on.
  void remove(Node& owner) {
    if (m_ring != nullptr) {
      (void)owner.removeChild(std::exchange(m_ring, nullptr));
    }
  }

private:
  Box* m_ring = nullptr;
};
