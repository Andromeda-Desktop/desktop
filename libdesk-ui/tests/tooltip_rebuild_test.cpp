#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "ui/tooltip/tooltip_manager.h"
#include "core/deferred_call.h"
#include "wayland/wayland_connection.h"
#include "wayland/toplevel_surface.h"

#include <cstdio>
#include <memory>

class TooltipManagerTestAccess {
public:
  static void showing(TooltipManager& manager) {
    manager.m_showTimer.stop();
    manager.m_state = TooltipManager::State::Showing;
  }
  static bool retargetQueued(const TooltipManager& manager) {
    return manager.m_retargetQueued || manager.m_reshowQueued || manager.m_showAfterDestroy;
  }
  static bool hasTarget(const TooltipManager& manager) { return manager.m_pendingArea != nullptr; }
  static bool timed(const TooltipManager& manager) { return manager.m_showTimer.active(); }
};

int main() {
  auto& mgr = TooltipManager::instance();
  InputDispatcher input;
  WaylandConnection connection;
  ToplevelSurface fixture(connection);
  auto* const parent = &fixture;
  const OutputId out = static_cast<OutputId>(1);
  input.setHoverChangeCallback([&](InputArea*, InputArea* next) { mgr.onHoverChange(next, parent, out); });

  const auto makeScene = [](bool hasTooltip) {
    auto root = std::make_unique<Node>();
    root->setSize(100, 100);
    auto area = std::make_unique<InputArea>();
    area->setFrameSize(100, 100);
    if (hasTooltip) {
      area->setTooltip("File");
    }
    root->addChild(std::move(area));
    return root;
  };

  auto first = makeScene(true);
  input.setSceneRoot(first.get());
  input.pointerEnter(20, 20, 1);
  if (!TooltipManagerTestAccess::hasTarget(mgr)) {
    return 1;
  }
  TooltipManagerTestAccess::showing(mgr);
  input.setSceneRoot(nullptr);
  first.reset();
  if (TooltipManagerTestAccess::hasTarget(mgr)) {
    std::fputs("removed node still owns the tooltip\n", stderr);
    return 1;
  }
  auto replacement = makeScene(true);
  input.setSceneRoot(replacement.get());
  for (auto& callback : DeferredCall::takePending()) {
    callback();
  }
  const bool delayed = TooltipManagerTestAccess::timed(mgr) && !TooltipManagerTestAccess::retargetQueued(mgr);
  if (!delayed) {
    std::fputs("rebuild reuses old tooltip instead of waiting for a fresh hover delay\n", stderr);
  }

  input.setSceneRoot(nullptr);
  replacement.reset();
  auto empty = makeScene(false);
  input.setSceneRoot(empty.get());
  for (auto& callback : DeferredCall::takePending()) {
    callback();
  }
  const bool hidden = !TooltipManagerTestAccess::hasTarget(mgr) && !TooltipManagerTestAccess::timed(mgr)
      && !TooltipManagerTestAccess::retargetQueued(mgr);
  input.setSceneRoot(nullptr);
  mgr.forceDestroy();
  return delayed && hidden ? 0 : 1;
}
