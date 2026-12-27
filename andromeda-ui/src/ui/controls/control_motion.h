#pragma once

#include "ui/controls/checkbox.h"
#include "ui/controls/segmented.h"
#include "ui/controls/toggle.h"

#include <string>
#include <unordered_map>
#include <variant>

class Node;

// Carries the motion of switches, checkboxes and segmented controls across a rebuild of the page that holds them: a
// control made anew starts where the one with its tab focus key stood and travels on from there.
class ControlMotion {
public:
  // Before the old controls go.
  void capture(const Node& root);
  // Once the new ones are in the scene. Forgets what was captured.
  void resume(Node& root);

private:
  void resumeIn(Node& node);

  std::unordered_map<std::string, std::variant<Toggle::Motion, Checkbox::Motion, Segmented::Motion>> m_motions;
};
