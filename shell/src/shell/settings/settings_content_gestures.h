#pragma once

#include "shell/settings/gesture_choices.h"

#include <functional>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Flex;
class SettingsControl;

namespace settings {

  class SettingsControlFactory;

  // "3 fingers sideways", "Workspaces", and an action's name as a gesture's menu shows them.
  [[nodiscard]] std::string gestureName(const gestures::Slot& slot);
  [[nodiscard]] std::string gestureUseName(gestures::Use use);
  [[nodiscard]] std::string gestureActionName(std::string_view action);

  struct SettingsGesturesContext {
    const SettingsControl* input = nullptr;
    SettingsControlFactory* factory = nullptr;
    bool touchpad = false;
    // The way the workspaces run, which the built-in gestures follow.
    bool workspacesHorizontal = false;
    // Gestures that show a menu for each way though one choice covers both (volume up and down), by slot id.
    const std::set<std::string, std::less<>>* split = nullptr;
    std::function<void(std::string slot, bool on)> setSplit;
    // Compositor settings and their new values, saved as one change.
    std::function<void(const std::vector<std::pair<std::string, std::string>>& writes)> set;
  };

  // "Touchpad gestures": a card for each gesture with its picture and what it does. Null without a touchpad, and with a
  // compositor whose gestures cannot be changed.
  [[nodiscard]] std::unique_ptr<Flex> makeSettingsGestures(const SettingsGesturesContext& ctx);

} // namespace settings
