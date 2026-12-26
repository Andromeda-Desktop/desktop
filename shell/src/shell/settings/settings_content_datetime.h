#pragma once

#include "config/config_types.h"
#include "dbus/timedate/timedate_service.h"

#include <functional>
#include <string>
#include <vector>

class Flex;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  struct SettingsDateTimeContext {
    float scale = 1.0F;
    // The part's rows, those that show now.
    std::vector<const SettingEntry*> rows;
    SettingsControlFactory* factory = nullptr;
    const TimeDateService* timedate = nullptr;
    const Config* config = nullptr;
    std::function<void(std::string)> setTimezone;
    std::function<void(bool)> setNtp;
    std::function<void(std::string)> setTimeText; // "YYYY-MM-DD HH:MM:SS" UTC
    std::function<void(std::vector<std::string>, ConfigOverrideValue)> setOverride;
    struct Account {
      std::string name;
      // Sync state ("Synced 5 min ago").
      std::string status;
      std::function<void()> open;
    };
    std::vector<Account> accounts;
    // The running clock shows another minute.
    std::function<void()> relayout;
    std::function<void()> addAccount;
    // Language and Region: the region sets the first day of the week.
    std::function<void()> openRegion;
  };

  // The time and how it is set, how it is written, the calendar and its events, and the weather.
  void addSettingsDateTime(Flex& content, const SettingsDateTimeContext& ctx);

} // namespace settings
