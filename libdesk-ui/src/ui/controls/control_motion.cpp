#include "ui/controls/control_motion.h"

#include "render/scene/input_area.h"

#include <type_traits>
#include <utility>

namespace {
  template <typename Control> std::string keyOf(const Control& control) {
    const InputArea* area = control.focusArea();
    return area != nullptr ? std::string(area->tabFocusKey()) : std::string{};
  }

  // Runs `visit` on `node` when it is one of the controls; false when it is not.
  template <typename AnyNode, typename Visit> bool visitControl(AnyNode& node, const Visit& visit) {
    const auto as = [&]<typename Control>(std::type_identity<Control>) {
      using Target = std::conditional_t<std::is_const_v<AnyNode>, const Control, Control>;
      auto* control = dynamic_cast<Target*>(&node);
      if (control != nullptr) {
        visit(*control);
      }
      return control != nullptr;
    };
    return as(std::type_identity<Toggle>{}) || as(std::type_identity<Checkbox>{}) || as(std::type_identity<Segmented>{});
  }
} // namespace

void ControlMotion::capture(const Node& root) {
  const bool control = visitControl(root, [this](const auto& found) {
    if (std::string key = keyOf(found); !key.empty()) {
      m_motions.insert_or_assign(std::move(key), found.motion());
    }
  });
  if (!control) {
    for (const auto& child : root.children()) {
      capture(*child);
    }
  }
}

void ControlMotion::resume(Node& root) {
  if (!m_motions.empty()) {
    resumeIn(root);
    m_motions.clear();
  }
}

void ControlMotion::resumeIn(Node& node) {
  const bool control = visitControl(node, [this](auto& found) {
    using Motion = std::remove_reference_t<decltype(found)>::Motion;
    const auto it = m_motions.find(keyOf(found));
    if (it == m_motions.end()) {
      return;
    }
    if (const auto* motion = std::get_if<Motion>(&it->second)) {
      found.continueFrom(*motion);
    }
  });
  if (!control) {
    for (const auto& child : node.children()) {
      resumeIn(*child);
    }
  }
}
