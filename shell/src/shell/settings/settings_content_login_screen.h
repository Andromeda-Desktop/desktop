#pragma once

#include <functional>
#include <string>
#include <utility>
#include <vector>

class Flex;

namespace settings {

  struct SettingsLoginScreenContext {
    float scale = 1.0F;
    // The installed login screens (unit, name); empty when Andromeda's is not among them.
    std::vector<std::pair<std::string, std::string>> screens;
    std::string active;
    // That the change applies at the next start, or why it failed.
    std::string status;
    bool error = false;
    std::function<void(std::string unit)> switchTo;
  };

  // On the Lock screen page: which login screen starts the desktop, and the way to Andromeda's and back.
  void addSettingsLoginScreen(Flex& content, const SettingsLoginScreenContext& ctx);

} // namespace settings
