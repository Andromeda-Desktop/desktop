#pragma once

#include "render/scene/node.h"

#include <functional>
#include <utility>

// The window's content: its owner places the parts, also while the window changes its size.
class Stage final : public Node {
public:
  using Place = std::function<void(float width, float height)>;
  void setPlace(Place place) { m_place = std::move(place); }

protected:
  LayoutSize doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) override {
    return constraints.constrain(LayoutSize{.width = constraints.hasMaxWidth ? constraints.maxWidth : width(),
                                            .height = constraints.hasMaxHeight ? constraints.maxHeight : height()});
  }
  void doLayout(Renderer& renderer) override {
    if (m_place) {
      m_place(width(), height());
    }
    Node::doLayout(renderer);
  }

private:
  Place m_place;
};
