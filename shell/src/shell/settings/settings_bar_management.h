#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

struct BarConfig;
struct BarMonitorOverride;
struct DockMonitorOverride;
struct Config;
class ConfigService;
class Flex;

namespace settings {

  struct SettingsBarManagementContext {
    const Config& config;
    ConfigService* configService = nullptr;
    float scale = 1.0F;
    std::string_view searchQuery;
    // The page part being drawn (settings_pages.h).
    std::string_view part;
    const BarConfig* selectedBar = nullptr;
    const BarMonitorOverride* selectedMonitorOverride = nullptr;
    const DockMonitorOverride* selectedDockMonitorOverride = nullptr;

    std::string& renamingBarName;
    std::string& renamingMonitorOverrideBarName;
    std::string& renamingMonitorOverrideMatch;
    std::string& renamingDockMonitorOverride;

    // Every bar, to pick the one the page shows, and the name of the one being made.
    std::vector<std::string> barNames;
    std::string& creatingBarName;
    std::function<void(std::string)> selectBar;
    std::function<void(std::string)> createBar;

    std::function<void()> requestRebuild;
    std::function<void(std::string, std::string)> renameBar;
    std::function<void(std::string)> deleteBar;
    std::function<void(std::string, int)> moveBar;
    std::function<void(std::string, std::string, std::string)> renameMonitorOverride;
    std::function<void(std::string, std::string)> deleteMonitorOverride;
    // Empty selects the settings for all displays; else a bar override's match or a dock override's table name.
    std::function<void(std::string)> selectMonitorOverride;
    std::function<void(std::string)> createMonitorOverride;
    std::function<void(std::string, std::string)> renameDockMonitorOverride;
    std::function<void(std::string)> deleteDockMonitorOverride;
    // Shows a destructive alert (title, body, action label); the action runs only on confirm.
    std::function<void(std::string, std::string, std::string, std::function<void()>)> confirmDelete;
  };

  // Which bar and whose screen the Bar page shows, while there is a choice.
  void addSettingsBarPickers(Flex& content, const SettingsBarManagementContext& ctx);
  // Another bar, and one that differs on one screen.
  void addSettingsBarMakers(Flex& group, const SettingsBarManagementContext& ctx);
  // The name, order and end of the bar, or of the screen's own bar or dock, that the page shows.
  void addSettingsBarManagement(Flex& content, SettingsBarManagementContext ctx);

} // namespace settings
