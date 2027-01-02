#pragma once

#include "shell/settings/idle_times.h"
#include "shell/settings/settings_row_pieces.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

class ActivityDetails;
class ActivityMonitor;
class Flex;
class Node;
class ScreenTimeService;
class PowerConfigService;
class SystemHealthService;
class PowerProfilesService;
class UPowerService;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  struct SettingsPowerContext {
    std::vector<const SettingEntry*> rows;
    SettingsControlFactory* factory = nullptr;
    float scale = 1.0F;
    UPowerService* upower = nullptr;
    PowerProfilesService* profiles = nullptr;
    PowerConfigService* powerConfig = nullptr;
    // Rules and the explain log of andromeda-system's session part (docs/system-health.md §6).
    SystemHealthService* health = nullptr;
    // Apps card: the Activity ranking (system/battery_impact.h) and per-app screen time.
    ActivityMonitor* activity = nullptr;
    const ActivityDetails* activityDetails = nullptr;
    ScreenTimeService* screenTime = nullptr;
    OpenPart parts;
    // When the screen goes dark, the session locks and the computer sleeps on a source.
    std::function<idle_times::Away(idle_times::Source)> away;
    // An app's picture by its icon name; null where the theme has none.
    std::function<std::unique_ptr<Node>(const std::string& icon, float size)> appIcon;
    // Opens Activity on a row key (empty: the Battery tab).
    std::function<void(const std::string&)> openActivity;
    // Rebuilds the page (battery history arrives after the first build).
    std::function<void()> rebuild;
    // The open detail ("app-rules:<title>": the App Rules list) and how to open one.
    std::string detail;
    std::function<void(std::string)> openDetail;
  };

  // The Battery page: how full it is and the power mode, when the screen rests, what the battery did, then the apps,
  // the buttons and the rare rest.
  void addSettingsPower(Flex& content, const SettingsPowerContext& ctx);

} // namespace settings
