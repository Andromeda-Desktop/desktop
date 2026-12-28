#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class InputArea;
class Node;

// What a node is to assistive technology. The AT-SPI bridge maps these to AT-SPI roles.
enum class AccessibleRole : std::uint8_t {
  None,
  Window,
  Panel,
  Button,
  ToggleButton,
  CheckBox,
  RadioButton,
  Slider,
  SpinButton,
  List,
  ListItem,
  TextField,
  Label,
  Image,
  Menu,
  MenuItem,
  Dialog,
  TabList,
  Tab,
  ScrollPane,
  ProgressBar,
  Separator,
  Terminal,
  // A text field whose content is secret, also while it is revealed: nothing reads it out of the card or enlarges it.
  PasswordField,
};

// The part of a text that assistive technology asks for around one character.
enum class TextUnit : std::uint8_t { Character, Word, Line, All };

struct TextPiece {
  std::string text;
  // Character offsets in the whole text.
  std::int32_t start = 0;
  std::int32_t end = 0;
};

// AT-SPI counts characters, not bytes.
[[nodiscard]] std::int32_t accessibleCharCount(std::string_view text) noexcept;
[[nodiscard]] std::size_t accessibleByteOffset(std::string_view text, std::int32_t chars) noexcept;

// `offset` counts characters. A line ends after its '\n'.
[[nodiscard]] TextPiece accessibleTextAt(const std::string& text, std::int32_t offset, TextUnit unit);

// Roles a user acts on: they must have a name (DESK_A11Y_STRICT=1 checks it).
[[nodiscard]] bool accessibleRoleNeedsName(AccessibleRole role) noexcept;
// "button", "list item": for the log.
[[nodiscard]] const char* accessibleRoleName(AccessibleRole role) noexcept;

struct AccessibleValue {
  double current = 0.0;
  double minimum = 0.0;
  double maximum = 1.0;
  double step = 0.0;
};

struct Accessible {
  AccessibleRole role = AccessibleRole::None;
  std::string name;
  std::string description;
  std::optional<AccessibleValue> value;
  std::optional<bool> checked;
  bool selected = false;
  bool expanded = false;
  bool expandable = false;
  bool disabled = false;
  // Transparent only because something else draws what it stands for (the lock screen's password field): it counts as
  // showing.
  bool drawnElsewhere = false;
  // Runs the default action (press, toggle, activate). Empty = no action.
  std::string actionName;
  // Text content of an editable or read-only text object; caretOffset counts characters.
  std::optional<std::string> text;
  std::int32_t caretOffset = 0;
  // Sets `value` on a user request from assistive technology (as a committed drag or key step).
  std::function<void(double)> setValue;
  // The character of `text` at a surface-local point. Empty = the control cannot tell.
  std::function<std::int32_t(float x, float y)> offsetAtPoint;
  // For a control whose name follows its tooltip or content: asked when the name is read; it wins over `name`.
  std::function<std::string()> nameSource;
  // Set by Node: unique per node for the process lifetime, so a freed node's address reuse is not the same object.
  std::uint64_t serial = 0;
};

// The visible labels inside `node`, each once: "Wi-Fi, Home".
[[nodiscard]] std::string accessibleContent(const Node& node);

// What assistive technology calls `node`: its nameSource, its name, or, for a control whose content is its name (a
// button, a row, a tab), that content; a switch, slider or field without any takes the text before it in its row. Empty
// without a role.
[[nodiscard]] std::string accessibleName(const Node& node);

// One accessible object of a surface, in tree order. Nodes without a role are left out; their accessible
// descendants join the nearest accessible ancestor.
struct AccessibleEntry {
  const Node* node = nullptr;
  int parent = -1;
  std::vector<int> children;
  // Surface-local logical coordinates.
  float x = 0.0F;
  float y = 0.0F;
  float width = 0.0F;
  float height = 0.0F;
  bool focusable = false;
  bool focused = false;
  bool showing = false;
};

// Entry 0 is `root` itself (role taken from it, or Window when it has none).
[[nodiscard]] std::vector<AccessibleEntry> buildAccessibleTree(const Node& root);

// The input area that holds focus or clicks for `node`: the first one in its subtree outside other exposed nodes.
[[nodiscard]] InputArea* accessibleInputSource(Node& node);

// Entries with a role in accessibleRoleNeedsName() and an empty name.
[[nodiscard]] std::vector<const Node*> unnamedAccessibles(const std::vector<AccessibleEntry>& tree);

// A showing control that assistive technology cannot tell: without a name, or, with role None, an area that takes
// the keyboard and belongs to no accessible node.
struct AccessibleGap {
  const Node* node = nullptr;
  AccessibleRole role = AccessibleRole::None;
  // The nearest named node above it and the text inside it, to find it in the code.
  std::string inside;
  std::string text;
  // Surface-local logical coordinates.
  float x = 0.0F;
  float y = 0.0F;
};

// `root` itself is left out: its surface gives it a title.
[[nodiscard]] std::vector<AccessibleGap> accessibleGaps(const Node& root);
