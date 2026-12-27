#pragma once

#include <functional>

class Node;

namespace row_clicks {

  // Anything a pointer press acts on; labels are input areas too but take no press.
  [[nodiscard]] bool isRowControl(Node* node);

  // A switch or menu a row click acts on, or nothing.
  [[nodiscard]] std::function<void()> rowActivation(Node* control);

  // Gives every hand-built row under `root` (a horizontal flex with a label and exactly one control, a switch or a
  // menu, and no click of its own) one click: a press anywhere on the row acts on that control. `own` sees each node
  // first and returns true for one it has bound itself.
  void bindRowClicks(Node& root, const std::function<bool(Node&)>& own = {});

} // namespace row_clicks
