#pragma once

#include <vector>

class InputArea;
class Node;

namespace shell_focus {

  // The controls under `node` that a click or the wheel does something on, in tree order: the innermost such areas
  // that show.
  void appendPressables(Node& node, std::vector<InputArea*>& out);

  // Publishes each of them to assistive technology as a button named by its visible text and its tooltip, unless a
  // control already stands for it.
  void markPressables(Node& node);

} // namespace shell_focus
