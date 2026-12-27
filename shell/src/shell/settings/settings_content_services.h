#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

class Flex;
class Node;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  struct SettingsServicesContext {
    std::vector<const SettingEntry*> rows; // the part's, those that show now
    SettingsControlFactory* factory = nullptr;
    float scale = 1.0F;
    struct Player {
      std::string label;
      // Shown in the island and the control center (not on shell.mpris.blacklist).
      bool shown = true;
      std::function<void(bool shown)> setShown;
    };
    // Running players first, then hidden players that are not running.
    std::vector<Player> players;
    bool playersLoaded = false;

    struct BackgroundApp {
      std::string id;
      std::string label;
      std::string icon;
      bool allowed = false;
      bool startsAtLogin = false;
    };
    // Grants of the Background portal (permission store table "background"); empty until loaded.
    std::vector<BackgroundApp> background;
    bool backgroundLoaded = false;
    std::function<void(std::string app, bool allowed)> setBackground;
    std::function<std::unique_ptr<Node>(const std::string& icon, float size)> appIcon;
    // The line that opens Android apps; null without what runs them.
    std::function<std::unique_ptr<Flex>()> androidApps;
  };

  // Apps and Services page (.agent/mockups/settings-d6.html §3): Media Players, Running in the Background.
  void addSettingsServices(Flex& content, const SettingsServicesContext& ctx);

} // namespace settings
