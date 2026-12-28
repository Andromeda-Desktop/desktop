#include "render/scene/accessible.h"

#include "render/scene/input_area.h"
#include "render/scene/node.h"

#include <algorithm>

namespace {

  bool leadByte(char c) noexcept { return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U; }

  // Controls whose content is their name: their descendants are not exposed (a button's label, a row's icon).
  bool isLeafRole(AccessibleRole role) noexcept {
    switch (role) {
    case AccessibleRole::Button:
    case AccessibleRole::ToggleButton:
    case AccessibleRole::CheckBox:
    case AccessibleRole::RadioButton:
    case AccessibleRole::Slider:
    case AccessibleRole::SpinButton:
    case AccessibleRole::ListItem:
    case AccessibleRole::TextField:
    case AccessibleRole::Label:
    case AccessibleRole::Image:
    case AccessibleRole::MenuItem:
    case AccessibleRole::Tab:
    case AccessibleRole::ProgressBar:
    case AccessibleRole::Separator:
    case AccessibleRole::Terminal:
    case AccessibleRole::PasswordField:
      return true;
    default:
      return false;
    }
  }

} // namespace

std::int32_t accessibleCharCount(std::string_view text) noexcept {
  return static_cast<std::int32_t>(std::ranges::count_if(text, leadByte));
}

std::size_t accessibleByteOffset(std::string_view text, std::int32_t chars) noexcept {
  std::size_t i = 0;
  for (std::int32_t seen = 0; i < text.size(); ++i) {
    if (leadByte(text[i]) && seen++ == chars) {
      break;
    }
  }
  return i;
}

TextPiece accessibleTextAt(const std::string& text, std::int32_t offset, TextUnit unit) {
  const std::int32_t count = accessibleCharCount(text);
  if (unit == TextUnit::All || count == 0) {
    return {text, 0, count};
  }
  offset = std::clamp(offset, 0, count - 1);
  std::int32_t start = offset;
  std::int32_t end = offset + 1;
  if (unit == TextUnit::Word || unit == TextUnit::Line) {
    const auto breakAt = [&](std::int32_t at) {
      const char c = text[accessibleByteOffset(text, at)];
      return c == '\n' || (unit == TextUnit::Word && c == ' ');
    };
    while (start > 0 && !breakAt(start - 1)) {
      --start;
    }
    if (unit == TextUnit::Word || !breakAt(offset)) {
      while (end < count && !breakAt(end)) {
        ++end;
      }
      end += unit == TextUnit::Line && end < count ? 1 : 0;
    }
  }
  const std::size_t from = accessibleByteOffset(text, start);
  return {text.substr(from, accessibleByteOffset(text, end) - from), start, end};
}

bool accessibleRoleNeedsName(AccessibleRole role) noexcept {
  switch (role) {
  case AccessibleRole::Button:
  case AccessibleRole::ToggleButton:
  case AccessibleRole::CheckBox:
  case AccessibleRole::RadioButton:
  case AccessibleRole::Slider:
  case AccessibleRole::SpinButton:
  case AccessibleRole::ListItem:
  case AccessibleRole::TextField:
  case AccessibleRole::MenuItem:
  case AccessibleRole::Dialog:
  case AccessibleRole::Tab:
  case AccessibleRole::Window:
  case AccessibleRole::PasswordField:
    return true;
  default:
    return false;
  }
}

const char* accessibleRoleName(AccessibleRole role) noexcept {
  switch (role) {
  case AccessibleRole::ToggleButton:
    return "switch";
  case AccessibleRole::CheckBox:
    return "check box";
  case AccessibleRole::RadioButton:
    return "radio button";
  case AccessibleRole::Slider:
    return "slider";
  case AccessibleRole::SpinButton:
    return "stepper";
  case AccessibleRole::ListItem:
    return "list item";
  case AccessibleRole::TextField:
    return "text field";
  case AccessibleRole::MenuItem:
    return "menu item";
  case AccessibleRole::Tab:
    return "tab";
  case AccessibleRole::Button:
    return "button";
  default:
    return "control";
  }
}

namespace {

  bool exposed(const Node& node) {
    const Accessible* accessible = node.accessible();
    return accessible != nullptr && accessible->role != AccessibleRole::None;
  }

  InputArea* asInput(Node& node) {
    auto* area = dynamic_cast<InputArea*>(&node);
    return area != nullptr && (area->focusable() || area->clickable()) ? area : nullptr;
  }

  InputArea* inputBelow(Node& node, bool focusable) {
    if (InputArea* area = asInput(node); area != nullptr && (area->focusable() || !focusable)) {
      return area;
    }
    for (const auto& child : node.children()) {
      if (exposed(*child)) {
        continue;
      }
      if (InputArea* area = inputBelow(*child, focusable); area != nullptr) {
        return area;
      }
    }
    return nullptr;
  }

  // Input areas are often children of the node with the role, or wrap it (a list row inside its click area). The one
  // that takes the keyboard wins: a list also holds its scrollbar.
  InputArea* inputSource(Node& node) {
    for (const bool focusable : {true, false}) {
      if (InputArea* area = inputBelow(node, focusable); area != nullptr) {
        return area;
      }
    }
    for (Node* parent = node.parent(); parent != nullptr && !exposed(*parent); parent = parent->parent()) {
      if (InputArea* area = asInput(*parent); area != nullptr) {
        return area;
      }
    }
    return nullptr;
  }

  const InputArea* focusSource(const Node& node) { return inputSource(const_cast<Node&>(node)); }

  void collect(const Node& node, int parent, bool parentShowing, std::vector<AccessibleEntry>& out) {
    const Accessible* record = node.accessible();
    const bool showing = (parentShowing && node.visible() && node.opacity() > 0.0F)
        || (node.visible() && record != nullptr && record->drawnElsewhere);
    int owner = parent;
    // An empty label says nothing: leave it out.
    if (const Accessible* accessible = node.accessible(); accessible != nullptr && accessible->role != AccessibleRole::None
        && !(accessible->role == AccessibleRole::Label && accessible->name.empty())) {
      AccessibleEntry entry;
      entry.node = &node;
      entry.parent = parent;
      Node::absolutePosition(&node, entry.x, entry.y);
      entry.width = node.width();
      entry.height = node.height();
      entry.showing = showing;
      if (const InputArea* area = focusSource(node); area != nullptr) {
        entry.focusable = area->focusable();
        entry.focused = area->focused();
      }
      owner = static_cast<int>(out.size());
      out.push_back(std::move(entry));
      out[static_cast<std::size_t>(parent)].children.push_back(owner);
    }
    if (owner != parent && isLeafRole(node.accessible()->role)) {
      return;
    }
    for (const auto& child : node.children()) {
      collect(*child, owner, showing, out);
    }
  }

} // namespace

std::vector<AccessibleEntry> buildAccessibleTree(const Node& root) {
  std::vector<AccessibleEntry> tree;
  AccessibleEntry rootEntry;
  rootEntry.node = &root;
  Node::absolutePosition(&root, rootEntry.x, rootEntry.y);
  rootEntry.width = root.width();
  rootEntry.height = root.height();
  rootEntry.showing = root.visible();
  tree.push_back(std::move(rootEntry));
  for (const auto& child : root.children()) {
    collect(*child, 0, tree.front().showing, tree);
  }
  return tree;
}

InputArea* accessibleInputSource(Node& node) { return inputSource(node); }

namespace {

  // A field's text is its value and may be secret; a slider's labels are its marks.
  bool namedByContent(AccessibleRole role) noexcept {
    switch (role) {
    case AccessibleRole::Button:
    case AccessibleRole::ToggleButton:
    case AccessibleRole::CheckBox:
    case AccessibleRole::RadioButton:
    case AccessibleRole::ListItem:
    case AccessibleRole::MenuItem:
    case AccessibleRole::Tab:
      return true;
    default:
      return false;
    }
  }

  void addContent(std::string& content, const Node& node) {
    if (!node.visible()) {
      return;
    }
    if (const Accessible* accessible = node.accessible();
        accessible != nullptr && accessible->role == AccessibleRole::Label) {
      if (const std::string text = accessibleName(node); !text.empty() && !content.contains(text)) {
        content += content.empty() ? text : ", " + text;
      }
    }
    for (const auto& child : node.children()) {
      addContent(content, *child);
    }
  }

  bool namedByRow(AccessibleRole role) noexcept {
    switch (role) {
    case AccessibleRole::ToggleButton:
    case AccessibleRole::CheckBox:
    case AccessibleRole::RadioButton:
    case AccessibleRole::Slider:
    case AccessibleRole::SpinButton:
    case AccessibleRole::TextField:
    case AccessibleRole::PasswordField:
      return true;
    default:
      return false;
    }
  }

  // Walks to `control` in tree order; `text` is then the first label after the control before it, a row's title.
  bool walkTo(const Node& node, const Node& control, std::string& text) {
    if (&node == &control) {
      return true;
    }
    if (!node.visible()) {
      return false;
    }
    if (const Accessible* accessible = node.accessible(); accessible != nullptr) {
      if (accessible->role == AccessibleRole::Label && text.empty()) {
        text = accessibleName(node);
      } else if (accessibleRoleNeedsName(accessible->role)) {
        text.clear();
        return false;
      }
    }
    return std::ranges::any_of(node.children(), [&](const auto& child) { return walkTo(*child, control, text); });
  }

  int controlsIn(const Node& node) {
    if (const Accessible* accessible = node.accessible();
        accessible != nullptr && accessibleRoleNeedsName(accessible->role)) {
      return 1;
    }
    int count = 0;
    for (const auto& child : node.children()) {
      count += controlsIn(*child);
    }
    return count;
  }

  std::string rowTitle(const Node& control) {
    constexpr int kRowDepth = 3;
    const Node* row = control.parent();
    // A radio button or a check box stands before its text.
    if (const AccessibleRole role = control.accessible()->role;
        row != nullptr && (role == AccessibleRole::RadioButton || role == AccessibleRole::CheckBox) && controlsIn(*row) == 1) {
      if (std::string text = accessibleContent(*row); !text.empty()) {
        return text;
      }
    }
    for (int depth = 0; depth < kRowDepth && row != nullptr; ++depth, row = row->parent()) {
      std::string text;
      if (walkTo(*row, control, text) && !text.empty()) {
        return text;
      }
      if (exposed(*row)) {
        break;
      }
    }
    return {};
  }

} // namespace

std::string accessibleContent(const Node& node) {
  std::string content;
  addContent(content, node);
  return content;
}

std::string accessibleName(const Node& node) {
  const Accessible* accessible = node.accessible();
  if (accessible == nullptr) {
    return {};
  }
  if (accessible->nameSource) {
    return accessible->nameSource();
  }
  std::string name = accessible->name;
  if (name.empty() && namedByContent(accessible->role)) {
    name = accessibleContent(node);
  }
  if (name.empty() && namedByRow(accessible->role)) {
    name = rowTitle(node);
  }
  return name;
}

std::vector<const Node*> unnamedAccessibles(const std::vector<AccessibleEntry>& tree) {
  std::vector<const Node*> unnamed;
  for (const AccessibleEntry& entry : tree) {
    const Accessible* accessible = entry.node->accessible();
    if (accessible != nullptr && accessibleRoleNeedsName(accessible->role) && accessibleName(*entry.node).empty()) {
      unnamed.push_back(entry.node);
    }
  }
  return unnamed;
}

namespace {

  // Says where a control stands, not what it is.
  bool isFrameRole(AccessibleRole role) noexcept {
    return role == AccessibleRole::Window || role == AccessibleRole::Panel || role == AccessibleRole::Dialog
        || role == AccessibleRole::ScrollPane;
  }

  AccessibleGap gapAt(const Node& node, AccessibleRole role) {
    AccessibleGap gap{.node = &node, .role = role, .text = accessibleContent(node)};
    for (const Node* parent = node.parent(); parent != nullptr && gap.inside.empty(); parent = parent->parent()) {
      gap.inside = accessibleName(*parent);
    }
    Node::absolutePosition(&node, gap.x, gap.y);
    return gap;
  }

  void collectUntold(const Node& node, const std::vector<const InputArea*>& told, std::vector<AccessibleGap>& gaps) {
    if (!node.visible() || node.opacity() <= 0.0F) {
      return;
    }
    if (const auto* area = dynamic_cast<const InputArea*>(&node);
        area != nullptr && area->focusable() && area->enabled() && !std::ranges::contains(told, area)) {
      gaps.push_back(gapAt(node, AccessibleRole::None));
    }
    if (exposed(node) && isLeafRole(node.accessible()->role)) {
      return;
    }
    for (const auto& child : node.children()) {
      collectUntold(*child, told, gaps);
    }
  }

} // namespace

std::vector<AccessibleGap> accessibleGaps(const Node& root) {
  std::vector<AccessibleGap> gaps;
  std::vector<const InputArea*> told;
  for (const AccessibleEntry& entry : buildAccessibleTree(root)) {
    const Accessible* accessible = entry.node->accessible();
    if (accessible == nullptr || accessible->role == AccessibleRole::None) {
      continue;
    }
    if (!isFrameRole(accessible->role)) {
      if (const InputArea* area = focusSource(*entry.node); area != nullptr) {
        told.push_back(area);
      }
    }
    if (entry.node != &root && entry.showing && accessibleRoleNeedsName(accessible->role)
        && accessibleName(*entry.node).empty()) {
      gaps.push_back(gapAt(*entry.node, accessible->role));
    }
  }
  collectUntold(root, told, gaps);
  return gaps;
}
