#include "shell/focus/pressables.h"

#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/tooltip_content.h"

#include <algorithm>
#include <string>
#include <variant>

namespace shell_focus {

  namespace {

    bool shown(const Node& node) {
      for (const Node* current = &node; current != nullptr; current = current->parent()) {
        if (!current->visible()) {
          return false;
        }
      }
      return true;
    }

    bool collect(Node& node, std::vector<InputArea*>& out) {
      if (!node.visible()) {
        return false;
      }
      bool below = false;
      for (const auto& child : node.children()) {
        below = collect(*child, out) || below;
      }
      if (below) {
        return true;
      }
      auto* area = dynamic_cast<InputArea*>(&node);
      if (area == nullptr || !area->enabled()
          || !((area->clickable() && area->acceptedButtons() != 0) || area->scrolls())) {
        return false;
      }
      out.push_back(area);
      return true;
    }

    // A role that already names a control the user presses.
    bool control(const Node& node) {
      const Accessible* accessible = node.accessible();
      return accessible != nullptr && accessible->role != AccessibleRole::Window
          && accessibleRoleNeedsName(accessible->role);
    }

    bool holdsControl(const Node& node) {
      return control(node) || std::ranges::any_of(node.children(), [](const auto& child) { return holdsControl(*child); });
    }

    void add(std::string& name, const std::string& part) {
      if (part.empty() || name.find(part) != std::string::npos) {
        return;
      }
      name += name.empty() ? part : ", " + part;
    }

    void addLabels(std::string& name, const Node& node) {
      if (!node.visible()) {
        return;
      }
      if (const Accessible* accessible = node.accessible();
          accessible != nullptr && accessible->role == AccessibleRole::Label) {
        add(name, accessibleName(*accessible));
      }
      for (const auto& child : node.children()) {
        addLabels(name, *child);
      }
    }

    std::string pressableName(const InputArea& area) {
      std::string name;
      addLabels(name, area);
      const TooltipContent tooltip = area.tooltipContent();
      if (const auto* text = std::get_if<std::string>(&tooltip)) {
        add(name, *text);
      } else if (const auto* rows = std::get_if<std::vector<TooltipRow>>(&tooltip)) {
        for (const TooltipRow& row : *rows) {
          add(name, row.key.empty() ? row.value : row.key + " " + row.value);
        }
      }
      return name;
    }

  } // namespace

  void appendPressables(Node& node, std::vector<InputArea*>& out) {
    if (shown(node)) {
      collect(node, out);
    }
  }

  void markPressables(Node& node) {
    std::vector<InputArea*> areas;
    collect(node, areas);
    for (InputArea* area : areas) {
      bool covered = area->accessible() != nullptr || holdsControl(*area);
      for (const Node* parent = area->parent(); !covered && parent != nullptr; parent = parent->parent()) {
        covered = control(*parent);
      }
      if (!covered) {
        area->setAccessible({
            .role = AccessibleRole::Button,
            .actionName = "press",
            .nameSource = [area] { return pressableName(*area); },
        });
      }
    }
  }

} // namespace shell_focus
