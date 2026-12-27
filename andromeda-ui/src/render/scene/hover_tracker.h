#pragma once

#include <memory>

class InputArea;

// A container told which of its descendants holds the pointer (a list that slides one hover pane between its rows).
// On each hover change the InputDispatcher calls hoverMoved with the hovered area under this node, or nullptr once
// the pointer left it. Derive after the Node base: this base is destroyed first, so a row freed with the container
// never reaches it.
class HoverTracker {
public:
  HoverTracker() = default;
  HoverTracker(const HoverTracker&) = delete;
  HoverTracker& operator=(const HoverTracker&) = delete;
  virtual ~HoverTracker() = default;

  virtual void hoverMoved(InputArea* area) = 0;

  [[nodiscard]] std::weak_ptr<bool> hoverToken() const noexcept { return m_token; }

private:
  std::shared_ptr<bool> m_token = std::make_shared<bool>(true);
};
