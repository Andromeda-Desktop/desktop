#include "config/config_migrations.h"

#include "config/schema/config_sections.h"
#include "config/widget_config.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace andromeda::config {
  namespace {

    // Versions 1-16 upgraded upstream Noctalia schemas and are retired; numbering continues so stored files stay valid.
    constexpr int kLockscreenThemeMigrationVersion = 17;
    // Fingerprint id for the [shell.animation] reminder; no stored-file migration carries this number.
    constexpr int kShellAnimationIssueVersion = 18;
    constexpr int kTaskbarCombineMigrationVersion = 19;
    // Fingerprint id for the kLegacyThemeKeys reminders; no stored-file migration carries this number.
    constexpr int kLegacyThemeKeyIssueVersion = 20;
    constexpr int kAccentSourceMigrationVersion = 21;
    // Fingerprint id for the [shell.screen_corners] reminder; no stored-file migration carries this number.
    constexpr int kShellScreenCornersIssueVersion = 22;
    constexpr int kHiddenCenterWidgetsMigrationVersion = 23;
    constexpr int kChromeHideMigrationVersion = 24;
    constexpr int kRetiredLookKeysMigrationVersion = 25;
    constexpr int kDesktopLayoutBarsMigrationVersion = 26;
    constexpr int kPluginSourcesMigrationVersion = 27;
    constexpr int kLockedScreenOffMigrationVersion = 28;
    constexpr int kKeyboardOpenMigrationVersion = 29;

    // on_screen_keyboard.open_on_touch (true | false) became open (touch | never).
    constexpr std::string_view kKeyboardOpenMessage = "open_on_touch is now open = \"never\", \"touch\" or \"click\"";

    template <typename OnChanged>
    void migrateKeyboardOpen(toml::table& root, OnChanged&& onChanged) {
      auto* keyboard = root["on_screen_keyboard"].as_table();
      const auto onTouch = keyboard != nullptr ? (*keyboard)["open_on_touch"].value<bool>() : std::nullopt;
      if (!onTouch.has_value()) {
        return;
      }
      if (!keyboard->contains("open")) {
        keyboard->insert("open", *onTouch ? "touch" : "never");
      }
      keyboard->erase("open_on_touch");
      onChanged();
    }

    void migrateKeyboardOpenSidecar(toml::table& root, const toml::table&, schema::Diagnostics& diag) {
      migrateKeyboardOpen(root, [&diag] {
        diag.warn("on_screen_keyboard.open_on_touch", std::string(kKeyboardOpenMessage));
      });
    }

    // The looks Backlit and Clear are gone: a file that names one follows the default, Soft. The user has nothing to
    // do, so config.toml gives no reminder.
    void eraseOldKeyboardLook(toml::table& root) {
      auto* keyboard = root["on_screen_keyboard"].as_table();
      const auto look = keyboard != nullptr ? (*keyboard)["look"].value<std::string>() : std::nullopt;
      if (look == "backlit" || look == "clear") {
        keyboard->erase("look");
      }
    }

    void migrateKeyboardLook(toml::table& root, const toml::table&, schema::Diagnostics&) { eraseOldKeyboardLook(root); }

    // 30 to 33 stay unused: `next` had these steps there (kNextNumbers).
    constexpr int kLivePlacesMigrationVersion = 34;
    constexpr int kToolsGroupMigrationVersion = 35;
    constexpr int kLiveCapsulesMigrationVersion = 36;
    constexpr int kDockPlaceMigrationVersion = 37;
    constexpr int kStatsMigrationVersion = 38;
    // Step 29 again: files written on `next` have a higher number and never ran it.
    constexpr int kKeyboardOpenAgainMigrationVersion = 39;
    constexpr int kPlainMenuBarMigrationVersion = 40;
    constexpr int kKeyboardLookMigrationVersion = 41;
    constexpr int kLockEyeMigrationVersion = 42;
    constexpr int kKeyboardButtonMigrationVersion = 43;

    // Files written on `next` before these steps moved carry the old numbers: every step up to that one has run.
    constexpr std::array<std::pair<int, int>, 3> kNextNumbers{{
        {30, kToolsGroupMigrationVersion},
        {31, kLiveCapsulesMigrationVersion},
        {32, kDockPlaceMigrationVersion},
    }};

    // lockscreen.style (ryoku | classic) became lockscreen.theme (ryoku | andromeda). keepRyokuWhenUnset writes ryoku
    // when neither key is set, for installs from before the theme key.
    template <typename OnChanged>
    void migrateLockscreenTheme(toml::table& root, bool keepRyokuWhenUnset, OnChanged&& onChanged) {
      auto* section = root["lockscreen"].as_table();
      const auto style = section != nullptr ? (*section)["style"].value<std::string>() : std::nullopt;
      if (section != nullptr && section->contains("theme")) {
        if (section->erase("style") > 0) {
          onChanged("lockscreen.style");
        }
        return;
      }
      if (!style.has_value() && !keepRyokuWhenUnset) {
        return;
      }
      if (section == nullptr) {
        root.insert_or_assign("lockscreen", toml::table{});
        section = root["lockscreen"].as_table();
      }
      section->insert_or_assign("theme", style.value_or("ryoku") == "classic" ? "andromeda" : "ryoku");
      if (section->erase("style") > 0) {
        onChanged("lockscreen.style");
      }
    }

    // lockscreen.logo was one switch for the lock screen and the login screen, on by default. The lock screen's is off
    // by default now, with the logo's eye alone in its place. Who switched the logo off keeps both screens without it,
    // and gets no eye either; who switched it on keeps it.
    void migrateLockEye(toml::table& root, const toml::table& base, schema::Diagnostics&) {
      const auto saved = root["lockscreen"]["logo"].value<bool>();
      if (saved.value_or(base["lockscreen"]["logo"].value_or(true))) {
        return;
      }
      auto* section = root["lockscreen"].as_table();
      if (section == nullptr) {
        section = root.insert_or_assign("lockscreen", toml::table{}).first->second.as_table();
      }
      for (const std::string_view key : {"logo_on_login", "eye"}) {
        if (!base["lockscreen"][key]) {
          section->insert(key, false); // a value already there stays
        }
      }
    }

    void migrateLockscreenThemeSidecar(toml::table& root, const toml::table&, schema::Diagnostics& diag) {
      // A file that records an older config_version comes from an install that had the Ryoku look; a fresh overrides
      // file has no version yet and keeps the Andromeda default.
      migrateLockscreenTheme(root, root.contains(kConfigVersionKey), [&diag](const std::string& path) {
        diag.warn(path, "lockscreen style is now theme");
      });
    }

    // taskbar combine_apps (bool) became an enum: true is "always", false is "never".
    void migrateTaskbarCombine(toml::table& root, const toml::table&, schema::Diagnostics& diag) {
      auto* widgets = root["widget"].as_table();
      if (widgets == nullptr) {
        return;
      }
      for (auto&& [name, node] : *widgets) {
        auto* widget = node.as_table();
        const auto combine = widget != nullptr ? (*widget)["combine_apps"].value<bool>() : std::nullopt;
        if (!combine.has_value()) {
          continue;
        }
        widget->insert_or_assign("combine_apps", *combine ? "always" : "never");
        diag.warn(std::format("widget.{}.combine_apps", name.str()), "combine_apps is now always, when_full or never");
      }
    }

    // theme.accent_source "color" became "theme"; a colour the compositor saved moves to "custom" on its first
    // settings batch (ConfigService::moveLegacyCompositorThemeKeys).
    constexpr std::string_view kAccentSourceMessage = "accent_source color is now theme or custom";

    template <typename OnChanged>
    void migrateAccentSource(toml::table& root, OnChanged&& onChanged) {
      auto* theme = root["theme"].as_table();
      if (theme == nullptr || (*theme)["accent_source"].value<std::string>() != "color") {
        return;
      }
      theme->insert_or_assign("accent_source", "theme");
      onChanged();
    }

    void migrateAccentSourceSidecar(toml::table& root, const toml::table&, schema::Diagnostics& diag) {
      migrateAccentSource(root, [&diag] { diag.warn("theme.accent_source", std::string(kAccentSourceMessage)); });
    }

    // Before version 23 the live activity island hid the center lane of an islands bar, so its widgets never showed.
    // They show now and take the island's rest pill: drop them so the bar keeps the look it had. A file with no
    // config_version is new, and its center widgets were added on purpose. A bar is an islands bar unless the overrides
    // file, or else the config files under it, set islands = false.
    void migrateHiddenCenterWidgets(toml::table& root, const toml::table& base, schema::Diagnostics& diag) {
      auto* bars = root["bar"].as_table();
      if (bars == nullptr || !root.contains(kConfigVersionKey)) {
        return;
      }
      for (auto&& [name, node] : *bars) {
        auto* bar = node.as_table();
        if (bar == nullptr
            || !(*bar)["islands"].value<bool>().value_or(base["bar"][name.str()]["islands"].value_or(true))) {
          continue;
        }
        if (bar->erase("center") > 0) {
          diag.warn(std::format("bar.{}.center", name.str()), "removed: an islands bar never showed these widgets");
        }
        if (auto* monitors = (*bar)["monitor"].as_table()) {
          for (auto&& [match, monitor] : *monitors) {
            if (auto* table = monitor.as_table(); table != nullptr && table->erase("center") > 0) {
              diag.warn(
                  std::format("bar.{}.monitor.{}.center", name.str(), match.str()),
                  "removed: an islands bar never showed these widgets"
              );
            }
          }
        }
      }
    }

    bool listContains(const toml::table& table, std::string_view key, std::string_view entry) {
      const auto* list = table[key].as_array();
      return list != nullptr
          && std::ranges::any_of(*list, [entry](const toml::node& node) { return node.value<std::string_view>() == entry; });
    }

    // The Windows and macOS layouts save their bar geometry with the bar, so a new default reaches a saved bar only here.
    void migrateDesktopLayoutBars(toml::table& root, const toml::table&, schema::Diagnostics&) {
      auto* bars = root["bar"].as_table();
      if (bars == nullptr) {
        return;
      }
      for (auto&& [name, node] : *bars) {
        auto* bar = node.as_table();
        if (bar == nullptr) {
          continue;
        }
        const bool taskbar = listContains(*bar, "center", "windows_taskbar");
        if (!taskbar && !listContains(*bar, "start", "macos_app")) {
          continue;
        }
        const auto replace = [](toml::table& table, std::string_view key, double from, double to) {
          if (table[key].value<double>() == from) {
            table.insert_or_assign(key, to);
          }
        };
        replace(*bar, "capsule_radius", 8.0, 12.0);
        if (auto* groups = (*bar)["capsule_group"].as_array()) {
          for (toml::node& group : *groups) {
            if (auto* table = group.as_table(); table != nullptr && (*table)["id"].value<std::string_view>() == "status") {
              replace(*table, "radius", 8.0, 12.0);
              if ((*table)["widget_spacing"].value<std::int64_t>() == 8) {
                table->insert_or_assign("widget_spacing", 16);
              }
            }
          }
        }
        const auto seedWidget = [&root](std::string_view widget, std::string_view key, std::int64_t value) {
          auto* widgets = root.insert("widget", toml::table{}).first->second.as_table();
          auto* table = widgets != nullptr ? widgets->insert(widget, toml::table{}).first->second.as_table() : nullptr;
          if (table != nullptr) {
            table->insert(key, value);
          }
        };
        if (!taskbar) {
          seedWidget("launcher_button", "cell_size", 16);
          seedWidget("control_center_button", "cell_size", 16);
          continue;
        }
        seedWidget("notifications", "cell_size", 40);
        if ((*bar)["padding"].value<std::int64_t>() == 0) {
          bar->insert_or_assign("padding", 12);
        }
      }
    }

    // A setup with enabled plugins and no source of its own used the built-in ones: keep them as removable sources.
    void migratePluginSources(toml::table& root, const toml::table& base, schema::Diagnostics&) {
      if (!root.contains(kConfigVersionKey)) {
        return;
      }
      const auto effectiveList = [&root, &base](std::string_view key) -> const toml::array* {
        const toml::array* own = root["plugins"][key].as_array();
        return own != nullptr ? own : base["plugins"][key].as_array();
      };
      const toml::array* enabled = effectiveList("enabled");
      if (enabled != nullptr && !enabled->empty() && effectiveList("source") == nullptr) {
        if (auto* plugins = root.insert("plugins", toml::table{}).first->second.as_table(); plugins != nullptr) {
          toml::array sources;
          for (const auto& [name, location] : {
                   std::pair{"official", "https://github.com/noctalia-dev/official-plugins"},
                   std::pair{"community", "https://github.com/noctalia-dev/community-plugins"},
               }) {
            sources.push_back(toml::table{{"name", name}, {"kind", "git"}, {"location", location}});
          }
          plugins->insert("source", std::move(sources));
        }
      }
      if (auto* plugins = root["plugins"].as_table();
          plugins != nullptr && (*plugins)["auto_update"].value<std::string_view>() == "official") {
        plugins->insert_or_assign("auto_update", "none");
      }
    }

    // Settings stores the idle rules as a whole, so the default that turns the screen off sooner on a locked session
    // (defaultIdleBehaviors) reaches a saved built-in rule only here. A rule that already turns it off that soon, or
    // never (0), stays as it is.
    void migrateLockedScreenOff(toml::table& root, const toml::table& base, schema::Diagnostics&) {
      constexpr double kLockedSeconds = 30.0;
      auto* behaviors = root["idle"]["behavior"].as_table();
      if (behaviors == nullptr || !root.contains(kConfigVersionKey)) {
        return;
      }
      for (const std::string_view name : {"screen-off", "screen-off-ac"}) {
        auto* rule = (*behaviors)[name].as_table();
        const auto under = base["idle"]["behavior"][name];
        if (rule == nullptr || rule->contains("locked_timeout") || under["locked_timeout"]) {
          continue;
        }
        const auto action = (*rule)["action"].value<std::string>();
        const auto timeout = (*rule)["timeout"].value<double>();
        if ((action.has_value() ? action : under["action"].value<std::string>()) == "screen_off"
            && (timeout.has_value() ? timeout : under["timeout"].value<double>()).value_or(0.0) > kLockedSeconds) {
          rule->insert("locked_timeout", kLockedSeconds);
        }
      }
    }

    // The lanes the Windows and macOS layouts have saved so far. A bar the user rearranged in any lane is theirs and
    // stays exactly as it is (user, 2026-12-24).
    using Lane = std::vector<std::string_view>;
    const std::array<Lane, 3> kWindowsCenters{{
        {"start", "search_pill", "task_view", "windows_taskbar"},
        {"start", "task_view", "windows_taskbar"},
        {"start", "windows_taskbar"},
    }};
    const std::array<Lane, 2> kWindowsEnds{{
        {"tray", "island_divider", "group:status", "control_center_button", "island_divider", "windows_clock", "notifications",
         "show_desktop"},
        {"tray", "island_divider", "group:status", "island_divider", "windows_clock", "notifications", "show_desktop"},
    }};

    const Lane kStatusMembers{"status_network", "status_volume", "status_battery"};
    const Lane kMacosStart{"brand", "macos_app"};
    const Lane kMacosEnd{"tray", "group:status", "launcher_button", "control_center_button", "macos_clock", "notifications"};
    // The same with the tools group, and the live capsules of the macOS layout.
    const Lane kWindowsToolsEnd{
        "tray", "group:tools", "island_divider", "group:status", "control_center_button", "island_divider", "windows_clock",
        "notifications", "show_desktop",
    };
    const Lane kMacosToolsEnd{
        "live_capsules", "tray", "group:tools", "group:status", "launcher_button", "control_center_button", "macos_clock",
        "notifications",
    };

    Lane savedLane(const toml::table& bar, std::string_view key) {
      Lane lane;
      if (const auto* list = bar[key].as_array(); list != nullptr) {
        for (const toml::node& entry : *list) {
          lane.push_back(entry.value<std::string_view>().value_or(""));
        }
      }
      return lane;
    }

    // The Windows layout's live places took over from its weather, which they show at rest.
    void migrateLivePlaces(toml::table& root, const toml::table&, schema::Diagnostics&) {
      auto* bars = root["bar"].as_table();
      if (bars == nullptr) {
        return;
      }
      for (auto&& [name, node] : *bars) {
        auto* bar = node.as_table();
        if (bar != nullptr && savedLane(*bar, "start") == Lane{"weather"}
            && std::ranges::contains(kWindowsCenters, savedLane(*bar, "center"))
            && std::ranges::contains(kWindowsEnds, savedLane(*bar, "end"))) {
          bar->insert_or_assign("start", toml::array{"live_places"});
        }
      }
    }

    // The Windows and macOS layouts gained a tools group (Shelf, clipboard, capture) after the tray.
    void migrateToolsGroup(toml::table& root, const toml::table&, schema::Diagnostics&) {
      auto* bars = root["bar"].as_table();
      if (bars == nullptr) {
        return;
      }
      for (auto&& [name, node] : *bars) {
        auto* bar = node.as_table();
        auto* end = bar != nullptr ? (*bar)["end"].as_array() : nullptr;
        auto* groups = bar != nullptr ? (*bar)["capsule_group"].as_array() : nullptr;
        if (end == nullptr || groups == nullptr) {
          continue;
        }
        const Lane start = savedLane(*bar, "start");
        const Lane center = savedLane(*bar, "center");
        const Lane saved = savedLane(*bar, "end");
        const bool windows = start == Lane{"live_places"} && std::ranges::contains(kWindowsCenters, center)
            && std::ranges::contains(kWindowsEnds, saved);
        const bool macos = start == kMacosStart && center.empty() && saved == kMacosEnd;
        if (!windows && !macos) {
          continue;
        }
        const auto isStatus = [](const toml::node& group) {
          const auto* table = group.as_table();
          return table != nullptr && (*table)["id"].value<std::string_view>() == "status";
        };
        const auto status = std::ranges::find_if(*groups, isStatus);
        if (status == groups->end() || savedLane(*status->as_table(), "members") != kStatusMembers) {
          continue;
        }
        // The status group's own look, so the two read as one row.
        toml::table tools = *status->as_table();
        tools.insert_or_assign("id", "tools");
        tools.insert_or_assign("members", toml::array{"shelf", "clipboard", "screenshot"});
        tools.insert_or_assign("padding", 0);
        groups->push_back(std::move(tools));
        end->insert(end->begin() + 1, "group:tools");
      }
    }

    // The macOS layout gained its live capsules before the tray.
    void migrateLiveCapsules(toml::table& root, const toml::table&, schema::Diagnostics&) {
      auto* bars = root["bar"].as_table();
      if (bars == nullptr) {
        return;
      }
      static const Lane kSaved{
          "tray", "group:tools", "group:status", "launcher_button", "control_center_button", "macos_clock", "notifications",
      };
      for (auto&& [name, node] : *bars) {
        auto* bar = node.as_table();
        if (bar != nullptr && savedLane(*bar, "start") == kMacosStart && savedLane(*bar, "center").empty()
            && savedLane(*bar, "end") == kSaved) {
          auto* end = (*bar)["end"].as_array();
          end->insert(end->begin(), "live_capsules");
        }
      }
    }

    // The Windows and macOS layouts gained the computer's numbers before their live things.
    void migrateStats(toml::table& root, const toml::table&, schema::Diagnostics&) {
      auto* bars = root["bar"].as_table();
      if (bars == nullptr) {
        return;
      }
      for (auto&& [name, node] : *bars) {
        auto* bar = node.as_table();
        if (bar == nullptr) {
          continue;
        }
        const Lane start = savedLane(*bar, "start");
        const Lane center = savedLane(*bar, "center");
        const Lane end = savedLane(*bar, "end");
        std::string_view lane;
        if (start == Lane{"live_places"} && std::ranges::contains(kWindowsCenters, center)
            && (end == kWindowsToolsEnd || std::ranges::contains(kWindowsEnds, end))) {
          lane = "start";
        } else if (start == kMacosStart && center.empty() && end == kMacosToolsEnd) {
          lane = "end";
        }
        if (!lane.empty()) {
          auto* widgets = (*bar)[lane].as_array();
          widgets->insert(widgets->begin(), "stats");
        }
      }
    }

    // The Windows and macOS layouts gained the on-screen keyboard's button after their tools.
    void migrateKeyboardButton(toml::table& root, const toml::table&, schema::Diagnostics&) {
      auto* bars = root["bar"].as_table();
      if (bars == nullptr) {
        return;
      }
      // Widgets the row gained later, which a saved bar can lack.
      const auto lane = [](const toml::table& bar, std::string_view key) {
        Lane saved = savedLane(bar, key);
        std::erase(saved, "typing_language");
        std::erase(saved, "stats");
        return saved;
      };
      for (auto&& [name, node] : *bars) {
        auto* bar = node.as_table();
        auto* groups = bar != nullptr ? (*bar)["capsule_group"].as_array() : nullptr;
        if (groups == nullptr) {
          continue;
        }
        const Lane start = lane(*bar, "start");
        const Lane center = lane(*bar, "center");
        const Lane end = lane(*bar, "end");
        const bool windows =
            start == Lane{"live_places"} && std::ranges::contains(kWindowsCenters, center) && end == kWindowsToolsEnd;
        const bool macos = start == kMacosStart && center.empty() && end == kMacosToolsEnd;
        if (!windows && !macos) {
          continue;
        }
        for (toml::node& entry : *groups) {
          auto* group = entry.as_table();
          if (group != nullptr
              && (*group)["id"].value<std::string_view>() == "tools"
              && savedLane(*group, "members") == Lane{"shelf", "clipboard", "screenshot"}) {
            (*group)["members"].as_array()->push_back("on_screen_keyboard");
          }
        }
      }
    }

    // The macOS layout's bar has no pills by default any more (user, 2026-12-28): a saved one keeps its lanes, with the
    // stats turned off and the live capsules only for what runs. The two settings hold for every bar, so a setup with a
    // second bar stays as it is, like a lane or a setting the user changed.
    void migratePlainMenuBar(toml::table& root, const toml::table& base, schema::Diagnostics&) {
      const toml::table* bar = nullptr;
      std::string_view barName;
      for (const toml::table* layer : {static_cast<const toml::table*>(&root), &base}) {
        const auto* bars = (*layer)["bar"].as_table();
        if (bars == nullptr) {
          continue;
        }
        for (const auto& [name, node] : *bars) {
          const auto* table = node.as_table(); // beside the bars stands their `order`
          if (table == nullptr || (bar != nullptr && name.str() == barName)) {
            continue;
          }
          if (bar != nullptr) {
            return;
          }
          bar = table;
          barName = name.str();
        }
      }
      if (bar == nullptr) {
        return;
      }
      Lane end = savedLane(*bar, "end");
      std::erase(end, "typing_language"); // newer than the stats: a saved bar can lack it
      static const Lane kSaved{
          "stats", "live_capsules", "tray", "group:tools", "group:status", "launcher_button", "control_center_button",
          "macos_clock", "notifications",
      };
      if (savedLane(*bar, "start") != kMacosStart || !savedLane(*bar, "center").empty() || end != kSaved) {
        return;
      }
      const auto turnOff = [&root, &base](std::string_view widget, std::string_view key) {
        if (base["widget"][widget][key]) {
          return;
        }
        auto* widgets = root.insert("widget", toml::table{}).first->second.as_table();
        auto* table = widgets != nullptr ? widgets->insert(widget, toml::table{}).first->second.as_table() : nullptr;
        if (table != nullptr) {
          table->insert(key, false); // a value of the user's own stays
        }
      };
      turnOff("stats", "enabled");
      turnOff("live_capsules", "show_at_rest");
    }

    // A dock takes the panel's place at the bottom only in a setup made since: one that stands beside such a panel now was
    // left there, and stays (user, 2026-12-24).
    void migrateDockPlace(toml::table& root, const toml::table& base, schema::Diagnostics&) {
      if (!root.contains(kConfigVersionKey) || root["dock"]["place"] || base["dock"]["place"]) {
        return;
      }
      const auto atBottom = [](const toml::table* bars) {
        if (bars == nullptr) {
          return false;
        }
        return std::ranges::any_of(*bars, [](const auto& entry) {
          const auto* bar = entry.second.as_table();
          if (bar == nullptr) {
            return false;
          }
          if ((*bar)["position"].template value<std::string_view>() == "bottom") {
            return true;
          }
          const auto* monitors = (*bar)["monitor"].as_table();
          return monitors != nullptr && std::ranges::any_of(*monitors, [](const auto& monitor) {
                   const auto* table = monitor.second.as_table();
                   return table != nullptr && (*table)["position"].template value<std::string_view>() == "bottom";
                 });
        });
      };
      if (!atBottom(root["bar"].as_table()) && !atBottom(base["bar"].as_table())) {
        return;
      }
      auto* dock = root["dock"].as_table();
      if (dock == nullptr) {
        dock = root.insert_or_assign("dock", toml::table{}).first->second.as_table();
      }
      dock->insert_or_assign("place", "edge");
    }

    constexpr std::array<std::string_view, 5> kOldChromeHideKeys = {
        "auto_hide", "smart_auto_hide", "reserve_space", "auto_hide_delay_ms", "show_on_workspace_switch",
    };

    [[nodiscard]] std::optional<bool> boolValue(const toml::table* table, std::string_view key) {
      return table != nullptr ? (*table)[key].value<bool>() : std::nullopt;
    }

    template <typename OnChanged>
    void migrateChromeHideTable(
        toml::table& table, const toml::table* baseTable, const toml::table* parentTable,
        const toml::table* baseParentTable, std::string_view path, OnChanged&& onChanged
    ) {
      const bool hasHide = table.contains("hide");
      const bool hasSmart = table.contains("smart_auto_hide");
      const bool hasAuto = table.contains("auto_hide");
      const auto resolve = [&](std::string_view key) {
        if (const auto v = table[key].value<bool>()) {
          return *v;
        }
        if (const auto v = boolValue(baseTable, key)) {
          return *v;
        }
        if (const auto v = boolValue(parentTable, key)) {
          return *v;
        }
        return boolValue(baseParentTable, key).value_or(false);
      };
      bool changed = false;
      if (!hasHide && (hasSmart || hasAuto)) {
        const bool smart = resolve("smart_auto_hide");
        const bool autoHide = resolve("auto_hide");
        const std::string_view hide = smart ? "covered" : (autoHide ? "always" : "never");
        table.insert_or_assign("hide", hide);
        changed = true;
      }
      for (const std::string_view key : kOldChromeHideKeys) {
        if (table.erase(key) > 0) {
          changed = true;
        }
      }
      if (changed) {
        onChanged(std::string(path));
      }
    }

    template <typename OnChanged>
    void migrateChromeHideSection(
        toml::table& section, const toml::table* baseSection, std::string_view path, OnChanged&& onChanged
    ) {
      if (auto* monitors = section["monitor"].as_table()) {
        const toml::table* baseMonitors = baseSection != nullptr ? (*baseSection)["monitor"].as_table() : nullptr;
        for (auto&& [match, monitor] : *monitors) {
          auto* table = monitor.as_table();
          if (table == nullptr) {
            continue;
          }
          const toml::table* baseMonitor = baseMonitors != nullptr ? (*baseMonitors)[match.str()].as_table() : nullptr;
          migrateChromeHideTable(
              *table, baseMonitor, &section, baseSection, std::format("{}.monitor.{}", path, match.str()), onChanged
          );
        }
      }
      migrateChromeHideTable(section, baseSection, nullptr, nullptr, path, onChanged);
    }

    template <typename OnChanged>
    void migrateChromeHide(toml::table& root, const toml::table& base, OnChanged&& onChanged) {
      if (auto* bars = root["bar"].as_table()) {
        const toml::table* baseBars = base["bar"].as_table();
        for (auto&& [name, node] : *bars) {
          auto* bar = node.as_table();
          if (bar == nullptr) {
            continue;
          }
          const toml::table* baseBar = baseBars != nullptr ? (*baseBars)[name.str()].as_table() : nullptr;
          migrateChromeHideSection(*bar, baseBar, std::format("bar.{}", name.str()), onChanged);
        }
      }
      if (auto* dock = root["dock"].as_table()) {
        migrateChromeHideSection(*dock, base["dock"].as_table(), "dock", onChanged);
      }
    }

    constexpr std::string_view kChromeHideMessage =
        "auto_hide, smart_auto_hide, reserve_space, auto_hide_delay_ms and show_on_workspace_switch are replaced by hide = \"never\" | \"covered\" | \"always\"";

    void migrateChromeHideSidecar(toml::table& root, const toml::table& base, schema::Diagnostics& diag) {
      migrateChromeHide(root, base, [&diag](const std::string& path) {
        diag.warn(path, std::string(kChromeHideMessage));
      });
    }

    struct RetiredKey {
      // A table path; "bar" and "widget" cover each named table under them.
      std::string_view section;
      std::string_view key;
    };

    constexpr std::array kOldBorderKeys = std::to_array<RetiredKey>({
        {"shell", "button_borders"},
        {"shell", "card_borders"},
        {"shell", "input_borders"},
        {"shell", "popup_borders"},
        {"osd", "border"},
    });

    constexpr std::array kRetiredKeys = std::to_array<RetiredKey>({
        {"shell", "show_close_buttons"},
        {"shell", "popup_shadows"},
        {"shell", "shelf"},
        {"shell", "button_borders"},
        {"shell", "card_borders"},
        {"shell", "input_borders"},
        {"shell", "popup_borders"},
        {"shell.shadow", "direction"},
        {"osd", "border"},
        {"theme", "sync_color_scheme"},
        {"bar", "layer"},
        {"bar", "background_opacity"},
        {"dock", "layer"},
        {"dock", "show_instance_count"},
        {"dock", "launcher_custom_image"},
        {"dock", "launcher_custom_image_colorize"},
        {"dock", "main_axis_padding"},
        {"dock", "cross_axis_padding"},
        {"dock", "item_spacing"},
        {"dock", "margin_ends"},
        {"dock", "margin_edge"},
        {"dock", "radius_top_left"},
        {"dock", "radius_top_right"},
        {"dock", "radius_bottom_left"},
        {"dock", "radius_bottom_right"},
        {"dock", "concave_edge_corners"},
        {"dock", "border"},
        {"dock", "border_width"},
        {"dock", "background_opacity"},
        {"dock", "shadow"},
        {"dock", "active_scale"},
        {"dock", "inactive_scale"},
        {"dock", "active_opacity"},
        {"dock", "inactive_opacity"},
        {"shell.panel", "floating_layer"},
        {"shell.panel", "borders"},
        {"shell.panel", "border_color"},
        {"shell.panel", "border_width"},
        {"shell.panel", "shadow"},
        {"shell.panel", "list_item_background"},
        {"shell.panel", "wallpaper_show_names"},
        {"shell.panel", "launcher_placement"},
        {"shell.panel", "open_near_click_launcher"},
        {"shell.panel", "clipboard_placement"},
        {"shell.panel", "clipboard_position"},
        {"shell.panel", "open_near_click_clipboard"},
        {"shell.panel", "polkit_placement"},
        {"shell.panel", "polkit_position"},
        {"shell.panel", "wallpaper_placement"},
        {"shell.panel", "wallpaper_position"},
        {"shell.panel", "open_near_click_wallpaper"},
        {"shell.panel", "control_center_position"},
        {"bar", "font_scale"},
        {"bar", "margin_opposite_edge"},
        {"bar", "radius"},
        {"bar", "concave_edge_corners"},
        {"bar", "border"},
        {"bar", "contact_shadow"},
        {"bar", "panel_overlap"},
        {"bar", "font_family"},
        {"bar", "font_weight"},
        {"bar", "color"},
        {"bar", "icon_color"},
        {"bar", "hover_highlight"},
        {"bar", "capsule"},
        {"bar", "capsule_fill"},
        {"bar", "capsule_foreground"},
        {"bar", "capsule_border"},
        {"bar", "capsule_border_width"},
        {"bar", "capsule_padding"},
        {"bar", "capsule_opacity"},
        {"bar", "dead_zone"},
        {"wallpaper", "transition_duration"},
        {"wallpaper", "edge_smoothness"},
        {"wallpaper.automation", "recursive"},
        {"wallpaper.automation", "pause_on_fullscreen"},
        {"shell.launcher", "show_navigation_labels"},
        {"shell.launcher", "show_session_button"},
        {"shell.launcher", "show_app_origin_indicator"},
        {"shell.launcher", "compact"},
        {"shell.launcher", "show_app_actions"},
        {"shell.launcher", "ignore_mouse"},
        {"shell.launcher", "fetch_exchange_rates"},
        {"shell.launcher", "auto_paste"},
        {"shell.launcher", "provider_prefix"},
        {"shell.launcher.providers.calculator", "prefix"},
        {"shell.launcher.providers.emoji", "prefix"},
        {"shell.launcher.providers.panels", "prefix"},
        {"shell.launcher.panels", "ignored"},
        {"shell.launcher.providers.session", "prefix"},
        {"shell.launcher.providers.wallpaper", "prefix"},
        {"shell.launcher.providers.windows", "prefix"},
        {"lockscreen", "monitors"},
        {"shell.privacy", "mic_filter_regex"},
        {"shell.privacy", "cam_filter_regex"},
        {"shell.privacy", "screen_filter_regex"},
        {"shell", "settings_expand_all_groups"},
        {"shell", "readline_shortcuts"},
        {"shell.keyboard_layout", "custom_labels"},
        {"shell", "launch_apps_custom_command"},
        {"shell", "clipboard_keep_from_closed_apps"},
        {"shell", "clipboard_confirm_clear_history"},
        {"shell.screenshot", "confirm_region"},
        {"shell.screenshot", "region_modifier"},
        {"shell.screenshot", "region_border_width"},
        {"shell.screenshot", "region_dim_opacity"},
        {"shell.screenshot", "show_region_hint"},
        {"shell.screenshot", "show_region_dimensions"},
        {"shell.screenshot", "skip_annotate_on_copy_save"},
        {"shell.screenshot", "close_on_copy"},
        {"shell.screenshot", "close_on_save"},
        {"shell.screenshot", "copy_on_close"},
        {"shell.screenshot", "quality"},
        {"shell.window_switcher", "show_caption"},
        {"shell.window_switcher", "show_count"},
        {"shell.window_switcher", "show_app_icon"},
        {"keybinds", "validate"},
        {"keybinds", "cancel"},
        {"keybinds", "left"},
        {"keybinds", "right"},
        {"keybinds", "up"},
        {"keybinds", "down"},
        {"keybinds", "tab_previous"},
        {"keybinds", "tab_next"},
        {"keybinds", "copy"},
        {"keybinds", "save"},
        {"keybinds", "delete"},
        {"keybinds", "select_all"},
        {"keybinds", "category_previous"},
        {"keybinds", "category_next"},
        {"system.monitor", "enabled"},
        {"system.monitor", "cpu_poll_seconds"},
        {"system.monitor", "gpu_poll_seconds"},
        {"system.monitor", "memory_poll_seconds"},
        {"system.monitor", "network_poll_seconds"},
        {"system.monitor", "disk_poll_seconds"},
        {"shell", "show_location"},
        {"weather", "effects"},
        {"weather", "refresh_minutes"},
        {"calendar", "event_date_format"},
        {"calendar", "event_time_format"},
        {"control_center.calendar", "hide_past_events"},
        {"control_center.calendar", "past_events_threshold_minutes"},
        {"calendar.reminders", "use_event_reminders"},
        {"calendar.reminders", "all_day_digest_time"},
        {"calendar", "refresh_minutes"},
        {"audio", "enable_power_sounds"},
        {"audio", "sound_theme"},
        {"shell.session", "show_shortcuts"},
        {"idle", "pre_action_fade_seconds"},
        {"notification", "show_actions"},
        {"osd", "orientation"},
        {"osd", "position"},
        {"osd", "position_vertical"},
        {"osd", "hide_delay_ms"},
        {"osd", "scale"},
        {"osd", "offset_x"},
        {"osd", "offset_y"},
        {"osd", "background_opacity"},
        {"osd", "border_color"},
        {"osd", "border_width"},
        {"osd", "follow_focused_output"},
        {"osd", "monitors"},
        {"osd.kinds", "volume"},
        {"osd.kinds", "volume_output"},
        {"osd.kinds", "volume_input"},
        {"osd.kinds", "brightness"},
        {"osd.kinds", "wifi"},
        {"osd.kinds", "bluetooth"},
        {"osd.kinds", "caffeine"},
        {"osd.kinds", "nightlight"},
        {"osd.kinds", "dnd"},
        {"osd.kinds", "lock_keys"},
        {"osd.kinds", "keyboard_layout"},
        {"osd.kinds", "media"},
        {"osd.kinds", "media_volume"},
        {"osd.kinds", "privacy"},
        {"osd.kinds", "custom"},
        {"osd.kinds", "power_profile"},
        {"osd.kinds", "keyboard_backlight"},
        {"osd", "kinds"},
        {"system.monitor", "cpu_usage_activity_threshold"},
        {"system.monitor", "cpu_temp_activity_threshold"},
        {"system.monitor", "cpu_freq_activity_threshold"},
        {"system.monitor", "gpu_usage_activity_threshold"},
        {"system.monitor", "gpu_temp_activity_threshold"},
        {"system.monitor", "gpu_vram_activity_threshold"},
        {"system.monitor", "ram_pct_activity_threshold"},
        {"system.monitor", "swap_pct_activity_threshold"},
        {"system.monitor", "net_rx_activity_threshold"},
        {"system.monitor", "net_tx_activity_threshold"},
        {"system.monitor", "cpu_usage_critical_threshold"},
        {"system.monitor", "cpu_temp_critical_threshold"},
        {"system.monitor", "cpu_freq_critical_threshold"},
        {"system.monitor", "gpu_usage_critical_threshold"},
        {"system.monitor", "gpu_temp_critical_threshold"},
        {"system.monitor", "gpu_vram_critical_threshold"},
        {"system.monitor", "ram_pct_critical_threshold"},
        {"system.monitor", "swap_pct_critical_threshold"},
        {"system.monitor", "net_rx_critical_threshold"},
        {"system.monitor", "net_tx_critical_threshold"},
        {"system.monitor", "cpu_temp_sensor_path"},
        {"system.monitor", "disk_used_pct_activity_threshold"},
        {"system.monitor", "disk_used_pct_critical_threshold"},
        {"system.monitor", "disk_used_activity_threshold"},
        {"system.monitor", "disk_used_critical_threshold"},
        {"system.monitor", "disk_free_pct_activity_threshold"},
        {"system.monitor", "disk_free_pct_critical_threshold"},
        {"system.monitor", "disk_free_activity_threshold"},
        {"system.monitor", "disk_free_critical_threshold"},
        {"system", "monitor"},
        {"shell.launcher", "gif_api_key"},
        {"location", "latitude"},
        {"location", "longitude"},
        {"calendar", "dedupe_ignore_patterns"},
        {"lockscreen", "transition_duration"},
        {"lockscreen", "edge_smoothness"},
        {"widget", "anchor"},
        {"widget", "font_family"},
        {"widget", "font_weight"},
        {"widget", "font_scale"},
        {"widget", "icon_color"},
        {"widget", "capsule_border"},
        {"widget", "capsule_border_width"},
        {"widget", "capsule_foreground"},
        {"widget", "capsule_padding"},
        {"widget", "capsule_radius"},
        {"widget", "capsule_opacity"},
        {"widget", "scroll_repeat"},
    });

    [[nodiscard]] toml::table* tableAt(toml::table& root, std::string_view section) {
      toml::table* cur = &root;
      while (!section.empty()) {
        const std::size_t dot = section.find('.');
        const std::string_view head = dot == std::string_view::npos ? section : section.substr(0, dot);
        cur = (*cur)[head].as_table();
        if (cur == nullptr) {
          return nullptr;
        }
        section = dot == std::string_view::npos ? std::string_view{} : section.substr(dot + 1);
      }
      return cur;
    }

    [[nodiscard]] const toml::table* tableAt(const toml::table& root, std::string_view section) {
      const toml::table* cur = &root;
      while (!section.empty()) {
        const std::size_t dot = section.find('.');
        const std::string_view head = dot == std::string_view::npos ? section : section.substr(0, dot);
        cur = (*cur)[head].as_table();
        if (cur == nullptr) {
          return nullptr;
        }
        section = dot == std::string_view::npos ? std::string_view{} : section.substr(dot + 1);
      }
      return cur;
    }

    // A full bar at background_opacity 0 has no surface (the macOS layout); solid_opacity 0 says that now.
    void keepBareBars(toml::table& root, const toml::table& base, schema::Diagnostics& diag) {
      std::set<std::string> names;
      for (const toml::table* bars : {base["bar"].as_table(), static_cast<const toml::table&>(root)["bar"].as_table()}) {
        if (bars == nullptr) {
          continue;
        }
        for (auto&& [name, node] : *bars) {
          if (node.is_table()) {
            names.emplace(name.str());
          }
        }
      }
      for (const std::string& name : names) {
        const toml::table* own = tableAt(std::as_const(root), "bar." + name);
        const toml::table* under = tableAt(base, "bar." + name);
        const auto effective = [own, under](std::string_view key) -> const toml::node* {
          const toml::node* node = own != nullptr ? own->get(key) : nullptr;
          return node != nullptr || under == nullptr ? node : under->get(key);
        };
        const toml::node* opacity = effective("background_opacity");
        const toml::node* islands = effective("islands");
        if (opacity == nullptr || opacity->value_or(1.0) > 0.0 || islands == nullptr || islands->value_or(true)
            || effective("solid_opacity") != nullptr) {
          continue;
        }
        if (!root.contains("bar")) {
          root.insert_or_assign("bar", toml::table{});
        }
        if (auto* bars = root["bar"].as_table()) {
          if (!bars->contains(name)) {
            bars->insert_or_assign(name, toml::table{});
          }
          if (auto* bar = (*bars)[name].as_table()) {
            bar->insert_or_assign("solid_opacity", 0.0);
            diag.warn(std::format("bar.{}.solid_opacity", name), "set to 0 from a background_opacity of 0");
          }
        }
      }
    }

    // The type `[widget.<name>]` resolves to, in readBarWidgetConfig's order.
    std::string barWidgetType(
        std::string_view name, const toml::table& entry, const toml::table& base, const toml::table& builtIn
    ) {
      if (const auto type = entry["type"].value<std::string>()) {
        return *type;
      }
      if (const auto type = base["widget"][name]["type"].value<std::string>()) {
        return *type;
      }
      return builtIn[name]["type"].value_or(std::string(name));
    }

    void migrateRetiredLookKeys(toml::table& root, const toml::table& base, schema::Diagnostics& diag) {
      keepBareBars(root, base, diag);
      // [widget.*] as it is with no file: the built-in widgets, none in a program without the widgets feature.
      const schema::SectionSpec* widgets = schema::findSection("widget");
      const toml::table builtIn = widgets != nullptr ? widgets->write(Config{}) : toml::table{};
      const auto* rootShell = root["shell"].as_table();
      if (rootShell == nullptr || !rootShell->contains("borders")) {
        bool anyBorderFalse = false;
        for (const RetiredKey& entry : kOldBorderKeys) {
          const auto v = boolValue(tableAt(root, entry.section), entry.key);
          const auto effective = v.has_value() ? v : boolValue(tableAt(base, entry.section), entry.key);
          if (effective.has_value() && !*effective) {
            anyBorderFalse = true;
            break;
          }
        }
        if (anyBorderFalse) {
          if (!root.contains("shell")) {
            root.insert_or_assign("shell", toml::table{});
          }
          if (auto* shell = root["shell"].as_table()) {
            shell->insert_or_assign("borders", false);
            diag.warn("shell.borders", "set to false from retired border settings");
          }
        }
      }

      for (const RetiredKey& entry : kRetiredKeys) {
        if (entry.section == "bar") {
          auto* bars = root["bar"].as_table();
          if (bars == nullptr) {
            continue;
          }
          for (auto&& [name, node] : *bars) {
            auto* bar = node.as_table();
            if (bar == nullptr) {
              continue;
            }
            if (bar->erase(entry.key) > 0) {
              diag.warn(std::format("bar.{}.{}", name.str(), entry.key), "removed retired setting");
            }
            if (auto* monitors = (*bar)["monitor"].as_table()) {
              for (auto&& [match, monitor] : *monitors) {
                if (auto* table = monitor.as_table(); table != nullptr && table->erase(entry.key) > 0) {
                  diag.warn(
                      std::format("bar.{}.monitor.{}.{}", name.str(), match.str(), entry.key),
                      "removed retired setting"
                  );
                }
              }
            }
          }
          continue;
        }
        if (entry.section == "widget") {
          auto* widgets = root["widget"].as_table();
          if (widgets == nullptr) {
            continue;
          }
          for (auto&& [name, node] : *widgets) {
            auto* widget = node.as_table();
            if (widget == nullptr || !widget->contains(entry.key)) {
              continue;
            }
            const std::string type = barWidgetType(name.str(), *widget, base, builtIn);
            // A plugin's manifest names its own settings, and it is not loaded while the config migrates.
            if (type.contains(':') || (entry.key == "capsule_radius" && widgetTypeReadsCapsuleRadius(type))) {
              continue;
            }
            widget->erase(entry.key);
            diag.warn(std::format("widget.{}.{}", name.str(), entry.key), "removed retired setting");
          }
          continue;
        }
        if (entry.section == "dock") {
          auto* dock = root["dock"].as_table();
          if (dock == nullptr) {
            continue;
          }
          if (dock->erase(entry.key) > 0) {
            diag.warn(std::format("dock.{}", entry.key), "removed retired setting");
          }
          if (auto* monitors = (*dock)["monitor"].as_table()) {
            for (auto&& [match, monitor] : *monitors) {
              if (auto* table = monitor.as_table(); table != nullptr && table->erase(entry.key) > 0) {
                diag.warn(std::format("dock.monitor.{}.{}", match.str(), entry.key), "removed retired setting");
              }
            }
          }
          continue;
        }
        if (auto* table = tableAt(root, entry.section); table != nullptr && table->erase(entry.key) > 0) {
          diag.warn(std::format("{}.{}", entry.section, entry.key), "removed retired setting");
        }
      }
    }

    std::uint64_t stableIssueHash(int migrationVersion, std::string_view path) {
      constexpr std::uint64_t kOffset = 14695981039346656037ULL;
      constexpr std::uint64_t kPrime = 1099511628211ULL;
      std::uint64_t hash = kOffset;
      const auto append = [&hash](std::string_view value) {
        for (const unsigned char byte : value) {
          hash ^= byte;
          hash *= kPrime;
        }
      };
      append(std::to_string(migrationVersion));
      append(":");
      append(path);
      return hash;
    }

    std::set<std::string> splitFingerprint(std::string_view fingerprint) {
      std::set<std::string> entries;
      std::size_t start = 0;
      while (start < fingerprint.size()) {
        const std::size_t end = fingerprint.find(',', start);
        const std::size_t length = end == std::string_view::npos ? fingerprint.size() - start : end - start;
        if (length > 0) {
          entries.emplace(fingerprint.substr(start, length));
        }
        if (end == std::string_view::npos) {
          break;
        }
        start = end + 1;
      }
      return entries;
    }

  } // namespace

  const std::vector<ConfigMigration>& configMigrations() {
    static const std::vector<ConfigMigration> migrations = {
        {
            .toVersion = kLockscreenThemeMigrationVersion,
            .summary = "lockscreen: style (ryoku | classic) is now theme (ryoku | andromeda)",
            .apply = migrateLockscreenThemeSidecar,
        },
        {
            .toVersion = kTaskbarCombineMigrationVersion,
            .summary = "taskbar: combine_apps (true | false) is now always | when_full | never",
            .apply = migrateTaskbarCombine,
        },
        {
            .toVersion = kAccentSourceMigrationVersion,
            .summary = "theme: accent_source color is now theme or custom",
            .apply = migrateAccentSourceSidecar,
        },
        {
            .toVersion = kHiddenCenterWidgetsMigrationVersion,
            .summary = "bar: center widgets an islands bar never showed are removed",
            .apply = migrateHiddenCenterWidgets,
        },
        {
            .toVersion = kChromeHideMigrationVersion,
            .summary = "bar/dock: auto_hide, smart_auto_hide, reserve_space, auto_hide_delay_ms and show_on_workspace_switch are now hide",
            .apply = migrateChromeHideSidecar,
        },
        {
            .toVersion = kRetiredLookKeysMigrationVersion,
            .summary = "shell/dock/bar/panel/osd: remove retired look keys and merge border toggles into shell.borders",
            .apply = migrateRetiredLookKeys,
        },
        {
            .toVersion = kDesktopLayoutBarsMigrationVersion,
            .summary = "bar: the Windows and macOS layouts round their cells at 12",
            .apply = migrateDesktopLayoutBars,
        },
        {
            .toVersion = kPluginSourcesMigrationVersion,
            .summary = "plugins: the former built-in sources become the user's own where plugins are enabled",
            .apply = migratePluginSources,
        },
        ConfigMigration{
            .toVersion = kLockedScreenOffMigrationVersion,
            .summary = "idle: the saved built-in screen-off rules turn the screen off after 30 s on a locked session",
            .apply = migrateLockedScreenOff,
        },
        ConfigMigration{
            .toVersion = kKeyboardOpenMigrationVersion,
            .summary = "on_screen_keyboard: open_on_touch (true | false) is now open (never | touch | click)",
            .apply = migrateKeyboardOpenSidecar,
        },
        {
            .toVersion = kLivePlacesMigrationVersion,
            .summary = "bar: the Windows layout shows live places where its weather was",
            .apply = migrateLivePlaces,
        },
        {
            .toVersion = kToolsGroupMigrationVersion,
            .summary = "bar: the Windows and macOS layouts gain the Shelf, clipboard and capture symbols",
            .apply = migrateToolsGroup,
        },
        {
            .toVersion = kLiveCapsulesMigrationVersion,
            .summary = "bar: the macOS layout says what you left and what is ahead",
            .apply = migrateLiveCapsules,
        },
        {
            .toVersion = kDockPlaceMigrationVersion,
            .summary = "dock: a dock beside a panel at the bottom keeps its place",
            .apply = migrateDockPlace,
        },
        {
            .toVersion = kStatsMigrationVersion,
            .summary = "bar: the Windows and macOS layouts show the computer's numbers",
            .apply = migrateStats,
        },
        {
            .toVersion = kKeyboardOpenAgainMigrationVersion,
            .summary = "on_screen_keyboard: open_on_touch is now open, for files that skipped step 29",
            .apply = migrateKeyboardOpenSidecar,
        },
        {
            .toVersion = kPlainMenuBarMigrationVersion,
            .summary = "bar: the macOS layout shows no numbers, and live capsules only while something runs",
            .apply = migratePlainMenuBar,
        },
        {
            .toVersion = kKeyboardLookMigrationVersion,
            .summary = "on_screen_keyboard: the looks backlit and clear became soft, the default",
            .apply = migrateKeyboardLook,
        },
        {
            .toVersion = kLockEyeMigrationVersion,
            .summary = "lockscreen: a logo that was off stays off on the login screen, and brings no eye",
            .apply = migrateLockEye,
        },
        {
            .toVersion = kKeyboardButtonMigrationVersion,
            .summary = "bar: the Windows and macOS layouts gain the on-screen keyboard's button",
            .apply = migrateKeyboardButton,
        },
    };
    return migrations;
  }

  int currentConfigVersion() {
    const auto& migrations = configMigrations();
    return migrations.empty() ? 0 : migrations.back().toVersion;
  }

  std::optional<int> storedConfigVersion(const toml::table& root, schema::Diagnostics& diag) {
    const toml::node* node = root.get(kConfigVersionKey);
    if (node == nullptr) {
      return 0;
    }

    const auto value = node->value<std::int64_t>();
    if (!value.has_value()) {
      diag.fatal(std::string(kConfigVersionKey), "expected a non-negative integer", "config.version.invalid");
      return std::nullopt;
    }
    if (*value < 0 || *value > std::numeric_limits<int>::max()) {
      diag.fatal(std::string(kConfigVersionKey), "expected a non-negative integer", "config.version.invalid");
      return std::nullopt;
    }

    const int version = static_cast<int>(*value);
    if (const auto moved = std::ranges::find(kNextNumbers, version, &std::pair<int, int>::first); moved != kNextNumbers.end()) {
      return moved->second;
    }
    if (version > currentConfigVersion()) {
      diag.fatal(
          std::string(kConfigVersionKey),
          std::format("version {} is newer than supported version {}", version, currentConfigVersion()),
          "config.version.unsupported"
      );
      return std::nullopt;
    }
    return version;
  }

  int applyPendingConfigMigrations(
      toml::table& root, const toml::table& base, int storedVersion, schema::Diagnostics& diag,
      std::span<const ConfigMigration> migrations
  ) {
    int appliedVersion = storedVersion;
    for (const ConfigMigration& migration : migrations) {
      if (migration.toVersion <= storedVersion) {
        continue;
      }
      migration.apply(root, base, diag);
      appliedVersion = migration.toVersion;
    }
    return appliedVersion;
  }

  namespace {

    // Pinned lists written by earlier releases name Settings by its old app id.
    void renamePinnedSettings(toml::table* owner) {
      toml::array* pinned = owner != nullptr ? (*owner)["pinned"].as_array() : nullptr;
      if (pinned == nullptr) {
        return;
      }
      for (toml::node& entry : *pinned) {
        if (auto* id = entry.as_string(); id != nullptr && id->get() == "dev.noctalia.Noctalia") {
          id->get() = "dev.andromeda.Settings";
        }
      }
    }

    void renameSettingsAppId(toml::table& root) {
      renamePinnedSettings(root["dock"].as_table());
      renamePinnedSettings(root["shell"]["launcher"].as_table());
      for (toml::table* group : {root["dock"]["monitor"].as_table(), root["widget"].as_table()}) {
        if (group == nullptr) {
          continue;
        }
        for (auto&& [name, entry] : *group) {
          renamePinnedSettings(entry.as_table());
        }
      }
    }

  } // namespace

  void normalizeLegacyConfig(toml::table& root, LegacyConfigIssues& issues) {
    renameSettingsAppId(root);
    migrateLockscreenTheme(root, false, [&issues](const std::string& path) {
      issues.push_back({
          .migrationVersion = kLockscreenThemeMigrationVersion,
          .path = path,
          .message = "lockscreen style is deprecated; use theme = \"ryoku\" or \"andromeda\"",
      });
    });
    migrateAccentSource(root, [&issues] {
      issues.push_back({
          .migrationVersion = kAccentSourceMigrationVersion,
          .path = "theme.accent_source",
          .message = std::string(kAccentSourceMessage),
      });
    });
    migrateKeyboardOpen(root, [&issues] {
      issues.push_back({
          .migrationVersion = kKeyboardOpenMigrationVersion,
          .path = "on_screen_keyboard.open_on_touch",
          .message = std::string(kKeyboardOpenMessage),
      });
    });
    eraseOldKeyboardLook(root);
    if (eraseLegacyShellAnimation(root)) {
      issues.push_back({
          .migrationVersion = kShellAnimationIssueVersion,
          .path = "shell.animation",
          .message = "shell.animation is ignored; set enabled and speed in the compositor's [animation] section",
      });
    }
    if (eraseLegacyShellScreenCorners(root)) {
      issues.push_back({
          .migrationVersion = kShellScreenCornersIssueVersion,
          .path = "shell.screen_corners",
          .message = "shell.screen_corners is ignored; set enabled and size in the compositor's [screen_corners] section",
      });
    }
    for (const LegacyThemeKey& legacy : eraseLegacyThemeKeys(root)) {
      issues.push_back({
          .migrationVersion = kLegacyThemeKeyIssueVersion,
          .path = std::format("{}.{}", legacy.section, legacy.key),
          .message = std::format("{}.{} is ignored; set \"{}\" in theme-overrides.toml [values] (or in Settings)",
                                 legacy.section, legacy.key, legacy.themeKey),
      });
    }
    const toml::table noBase;
    migrateChromeHide(root, noBase, [&issues](const std::string& path) {
      issues.push_back({
          .migrationVersion = kChromeHideMigrationVersion,
          .path = path,
          .message = std::string(kChromeHideMessage),
      });
    });
  }

  std::vector<std::pair<std::string, std::string>> legacyShellAnimationSettings(const toml::table& root) {
    std::vector<std::pair<std::string, std::string>> settings;
    const auto* section = root["shell"]["animation"].as_table();
    if (section == nullptr) {
      return settings;
    }
    if (const auto enabled = (*section)["enabled"].value<bool>(); enabled.has_value() && !*enabled) {
      settings.emplace_back("animation.enabled", "false");
    }
    if (const auto speed = (*section)["speed"].value<double>(); speed.has_value() && std::isfinite(*speed) && *speed != 1.0) {
      settings.emplace_back("animation.speed", std::format("{:g}", std::clamp(*speed, 0.05, 4.0)));
    }
    return settings;
  }

  bool eraseLegacyShellAnimation(toml::table& root) {
    auto* shell = root["shell"].as_table();
    return shell != nullptr && shell->erase("animation") > 0;
  }

  std::vector<std::pair<std::string, std::string>> legacyShellScreenCornersSettings(const toml::table& root) {
    std::vector<std::pair<std::string, std::string>> settings;
    const auto* section = root["shell"]["screen_corners"].as_table();
    if (section == nullptr) {
      return settings;
    }
    if (const auto enabled = (*section)["enabled"].value<bool>(); enabled.value_or(false)) {
      settings.emplace_back("screen_corners.enabled", "true");
    }
    if (const auto size = (*section)["size"].value<std::int64_t>(); size.has_value() && *size != 32) {
      settings.emplace_back("screen_corners.size", std::format("{}", std::clamp<std::int64_t>(*size, 1, 100)));
    }
    return settings;
  }

  bool eraseLegacyShellScreenCorners(toml::table& root) {
    auto* shell = root["shell"].as_table();
    return shell != nullptr && shell->erase("screen_corners") > 0;
  }

  std::vector<LegacyThemeKey> eraseLegacyThemeKeys(toml::table& root) {
    std::vector<LegacyThemeKey> erased;
    for (const LegacyThemeKey& legacy : kLegacyThemeKeys) {
      if (auto* section = root[legacy.section].as_table(); section != nullptr && section->erase(legacy.key) > 0) {
        erased.push_back(legacy);
      }
    }
    return erased;
  }

  bool isRetiredConfigPath(std::string_view path) {
    const auto matchesKey = [](std::string_view section, std::string_view key) {
      return std::ranges::any_of(kRetiredKeys, [section, key](const RetiredKey& entry) {
        return entry.section == section && (entry.key == key || (entry.key == "dead_zone" && key.starts_with("dead_zone.")));
      });
    };
    if (path.starts_with("bar.")) {
      const std::string_view rest = path.substr(4);
      const std::size_t nameDot = rest.find('.');
      if (nameDot == std::string_view::npos) {
        return false;
      }
      std::string_view key = rest.substr(nameDot + 1);
      if (key.starts_with("monitor.")) {
        const std::string_view monRest = key.substr(8);
        const std::size_t monDot = monRest.find('.');
        if (monDot == std::string_view::npos) {
          return false;
        }
        key = monRest.substr(monDot + 1);
      }
      return matchesKey("bar", key);
    }
    if (path.starts_with("widget.")) {
      return matchesKey("widget", path.substr(path.rfind('.') + 1));
    }
    if (path.starts_with("dock.monitor.")) {
      const std::string_view monRest = path.substr(13);
      const std::size_t monDot = monRest.find('.');
      return monDot != std::string_view::npos && matchesKey("dock", monRest.substr(monDot + 1));
    }
    const std::size_t lastDot = path.rfind('.');
    if (lastDot == std::string_view::npos) {
      return false;
    }
    return matchesKey(path.substr(0, lastDot), path.substr(lastDot + 1));
  }

  std::string legacyConfigIssueFingerprint(const LegacyConfigIssues& issues) {
    std::set<std::string> entries;
    for (const LegacyConfigIssue& issue : issues) {
      entries.insert(std::format("{:016x}", stableIssueHash(issue.migrationVersion, issue.path)));
    }

    std::string fingerprint;
    for (const std::string& entry : entries) {
      if (!fingerprint.empty()) {
        fingerprint.push_back(',');
      }
      fingerprint += entry;
    }
    return fingerprint;
  }

  bool legacyConfigFingerprintHasNewIssues(std::string_view currentFingerprint, std::string_view previousFingerprint) {
    const std::set<std::string> current = splitFingerprint(currentFingerprint);
    const std::set<std::string> previous = splitFingerprint(previousFingerprint);
    return std::ranges::any_of(current, [&previous](const std::string& entry) { return !previous.contains(entry); });
  }

  bool legacyConfigReminderIntervalElapsed(std::int64_t nowEpochSeconds, std::int64_t previousEpochSeconds) {
    return previousEpochSeconds > nowEpochSeconds
        || nowEpochSeconds - previousEpochSeconds >= kLegacyConfigReminderIntervalSeconds;
  }

} // namespace andromeda::config
