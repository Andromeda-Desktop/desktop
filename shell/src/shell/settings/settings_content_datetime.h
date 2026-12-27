#pragma once

#include "config/config_types.h"
#include "dbus/timedate/timedate_service.h"
#include "shell/settings/settings_row_pieces.h"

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
    OpenPart parts;
  };

  // "Kathmandu" for "Asia/Kathmandu": this computer's zone by its place; empty where it cannot be told.
  [[nodiscard]] std::string zoneCity();

  // The clock, the zone, the calendar accounts and, behind "More", how dates and the calendar behave.
  void addSettingsDateTime(Flex& content, const SettingsDateTimeContext& ctx);
  // The weather, which stands under the language: `entries` are the date and time part's rows.
  void addSettingsWeather(
      Flex& content, SettingsControlFactory& factory, std::vector<const SettingEntry*> entries,
      const std::function<void()>& openPrivacy
  );

} // namespace settings
