#include "render/scene/node.h"
#include "render/scene/rect_node.h"

#include <cstdio>
#include <cstdlib>
#include <memory>

namespace {
  void require(bool value, const char* message) {
    if (!value) {
      std::fprintf(stderr, "FAIL: %s\n", message);
      std::exit(1);
    }
  }

  void alpha(RectNode& rect, float value) {
    auto style = rect.style();
    style.fill.a = value;
    rect.setStyle(style);
  }

  RectNode* addTransparent(Node& parent) {
    auto rect = std::make_unique<RectNode>();
    alpha(*rect, 0.2F);
    return static_cast<RectNode*>(parent.addChild(std::move(rect)));
  }
} // namespace

int main() {
  Node first;
  Node second;
  require(!first.subtreeMayCoverOpaque(), "empty root");
  auto* group = first.addChild(std::make_unique<Node>());
  require(!first.subtreeMayCoverOpaque(), "empty grouping subtree");

  auto* one = addTransparent(*group);
  require(!first.subtreeMayCoverOpaque(), "visible transparent material cannot cover");
  alpha(*one, 1.0F);
  require(first.subtreeMayCoverOpaque(), "style activation invalidates ancestor summary");
  one->setVisible(false);
  one->setOpacity(0.2F);
  require(first.subtreeMayCoverOpaque(), "membership ignores visibility and effective opacity conservatively");
  one->setVisible(true);
  one->setOpacity(1.0F);

  auto* otherGroup = first.addChild(std::make_unique<Node>());
  auto* two = addTransparent(*otherGroup);
  require(first.subtreeMayCoverOpaque(), "first child covers");
  // The previously cached true root could have short-circuited before otherGroup.
  alpha(*two, 1.0F);
  alpha(*one, 0.2F);
  require(first.subtreeMayCoverOpaque(), "activation of a previously unvisited child is visible after first loses cover");
  alpha(*two, 0.2F);
  require(!first.subtreeMayCoverOpaque(), "both materials inactive");

  alpha(*one, 1.0F);
  auto style = one->style();
  style.fillMode = FillMode::LinearGradient;
  one->setStyle(style);
  require(!first.subtreeMayCoverOpaque(), "gradient not a solid cover");
  style.fillMode = FillMode::Solid;
  style.logicalInset.left = 1.0F;
  one->setStyle(style);
  require(!first.subtreeMayCoverOpaque(), "inset not a full cover");
  style.logicalInset = {};
  style.outerShadow = OuterShadow::Drop;
  one->setStyle(style);
  require(!first.subtreeMayCoverOpaque(), "shadow not a conservative solid cover");
  style.outerShadow = OuterShadow::None;
  style.invertFill = true;
  one->setStyle(style);
  require(!first.subtreeMayCoverOpaque(), "inverted fill cannot cover");
  style.invertFill = false;
  style.shadowExclusion = true;
  one->setStyle(style);
  require(!first.subtreeMayCoverOpaque(), "shadow exclusion cannot cover");
  style.shadowExclusion = false;
  style.corners.tl = CornerShape::Concave;
  one->setStyle(style);
  require(!first.subtreeMayCoverOpaque(), "concave corner material cannot cover");
  style.corners = {};
  style.fill.a = 0.999F;
  one->setStyle(style);
  require(!first.subtreeMayCoverOpaque(), "nearly opaque is not opaque");
  style.fill.a = 1.0F;
  style.radius = Radii{8.0F};
  one->setStyle(style);
  require(first.subtreeMayCoverOpaque(), "rounded opaque material may cover an interior pass");

  auto detached = first.removeChild(group);
  require(detached != nullptr && detached->subtreeMayCoverOpaque(), "detached group retains summary");
  require(!first.subtreeMayCoverOpaque(), "old parent invalidated on removal");
  require(!second.subtreeMayCoverOpaque(), "new parent initially empty");
  second.insertChildAt(0, std::move(detached));
  require(second.subtreeMayCoverOpaque(), "new ancestors invalidated on insertion");
  alpha(*one, 0.2F);
  require(!second.subtreeMayCoverOpaque(), "subsequent style edit reaches new parent");
  alpha(*one, 1.0F);
  require(second.subtreeMayCoverOpaque(), "subsequent material activation");

  auto child = group->removeChild(one);
  require(child != nullptr && child->subtreeMayCoverOpaque(), "detached opaque leaf");
  require(!second.subtreeMayCoverOpaque(), "removing only opaque leaf clears ancestors");
  first.insertChildAt(0, std::move(child));
  require(first.subtreeMayCoverOpaque(), "previously false root receives opaque leaf");
  alpha(*one, 0.0F);
  require(!first.subtreeMayCoverOpaque(), "reparented leaf deactivates correct root");
  require(!second.subtreeMayCoverOpaque(), "old root remains false");

  std::puts("PASS: conservative subtree membership across material and ownership changes");
}
