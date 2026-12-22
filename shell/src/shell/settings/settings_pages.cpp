#include "shell/settings/settings_pages.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <string>
#include <variant>

namespace settings {
  namespace {

    using S = SettingsSection;

    constexpr std::array<S, 4> kAppearance{S::Appearance, S::WindowStyle, S::TextScale, S::Motion};
    constexpr std::array<S, 1> kWallpaper{S::Wallpaper};
    constexpr std::array<S, 1> kDisplays{S::Displays};
    constexpr std::array<S, 1> kNotifications{S::Notifications};
    constexpr std::array<S, 2> kDesktopDock{S::Dock, S::Desktop};
    constexpr std::array<S, 3> kBar{S::Bar, S::ControlCenter, S::Panels};
    constexpr std::array<std::string_view, 8> kDesktopDockClusters{
        "position-spacing", "dock-indicators", "dock-launcher", "focus-styling", "corners",
        "dock-surface", "pinned-apps", "screen-corners",
    };
    constexpr std::array<std::string_view, 4> kNotificationsClusters{
        "notification-more", "osd-placement", "osd-look", "kinds",
    };
    constexpr std::array<std::string_view, 9> kBarClusters{
        "position-spacing", "corners", "border-shadow", "widgets", "capsules",
        "empty-clicks", "empty-scroll", "panel-look", "panel-placement",
    };
    constexpr std::array<S, 1> kLauncher{S::Launcher};
    constexpr std::array<S, 3> kWindows{S::Windows, S::Layout, S::Overview};
    // The input page holds keyboard and pointer options in one block until it is split.
    constexpr std::array<S, 3> kKeyboard{S::Keybinds, S::Shortcuts, S::Input};
    constexpr std::array<S, 1> kDevices{S::Devices};
    constexpr std::array<S, 1> kPower{S::Power};
    constexpr std::array<S, 2> kPrivacy{S::Security, S::Location};
    constexpr std::array<S, 2> kDateTime{S::DateTime, S::Calendar};
    constexpr std::array<S, 1> kLanguage{S::Language};
    constexpr std::array<S, 1> kDefaultApps{S::DefaultApps};
    constexpr std::array<S, 1> kScreenshot{S::Screenshot};
    constexpr std::array<S, 1> kServices{S::Services};
    constexpr std::array<S, 1> kPlugins{S::Plugins};
    constexpr std::array<S, 1> kAutomation{S::Hooks};
    constexpr std::array<S, 2> kAbout{S::System, S::Shell};

    constexpr PageGroup kConn = PageGroup::Connectivity;
    constexpr PageGroup kPers = PageGroup::Personalize;
    constexpr PageGroup kDev = PageGroup::Device;
    constexpr PageGroup kApps = PageGroup::WindowsAndApps;
    constexpr PageGroup kSys = PageGroup::System;
    constexpr PageGroup kMore = PageGroup::More;

    // IA order (.agent/mockups/settings-ia.html).
    const std::array<SettingsPage, 30> kPages{{
        {"wifi", kConn, "wifi", {}},
        {"bluetooth", kConn, "bluetooth", {}},
        {"network", kConn, "world", {}},
        {"appearance", kPers, "palette", kAppearance},
        {"wallpaper", kPers, "photo", kWallpaper},
        {"lock-screen", kPers, "lock", {}},
        {"desktop-dock", kPers, "layout-bottombar", kDesktopDock, true, {}, kDesktopDockClusters},
        {"bar", kPers, "crop-3-2", kBar, true, {}, kBarClusters},
        {"notifications", kPers, "bell", kNotifications, true, {}, kNotificationsClusters},
        {"displays", kDev, "device-desktop", kDisplays},
        {"sound", kDev, "volume", {}},
        {"power", kDev, "bolt", kPower},
        {"keyboard", kDev, "keyboard", kKeyboard},
        {"mouse", kDev, "mouse", {}},
        {"printers", kDev, "printer", {}},
        {"devices", kDev, "device-mobile", kDevices},
        {"windows", kApps, "window", kWindows},
        {"launcher", kApps, "rocket", kLauncher},
        {"screenshot", kApps, "screenshot", kScreenshot},
        {"default-apps", kApps, "apps", kDefaultApps},
        {"privacy", kSys, "shield-lock", kPrivacy},
        {"date-time", kSys, "clock", kDateTime},
        {"software-update", kSys, "download", {}},
        {"about", kSys, "info-circle", kAbout},
        {"services", kMore, "adjustments-horizontal", kServices},
        {"plugins", kMore, "puzzle", kPlugins},
        {"automation", kMore, "link", kAutomation},
        {"problems", kMore, "alert-triangle", {}},
        {"users", kSys, "user", {}, false},
        {"language", kSys, "language", kLanguage, false, "date-time"},
    }};

    // Legacy section ids that no longer name a page of their own.
    struct Alias {
      std::string_view id;
      std::string_view page;
    };
    constexpr std::array<Alias, 9> kAliases{{
        {"dock", "desktop-dock"},
        {"desktop", "desktop-dock"},
        {"panels", "bar"},
        {"control-center", "bar"},
        {"keybinds", "keyboard"},
        {"shortcuts", "keyboard"},
        {"input", "keyboard"},
        {"security", "privacy"},
        {"location", "privacy"},
    }};

    // A path prefix that moves its rows to another page; the first match wins.
    struct PageRule {
      std::string_view prefix;
      std::string_view page;
    };
    constexpr std::array<PageRule, 13> kPageRules{{
        {"shell.avatar_path", "users"},
        {"shell.lang", "language"},
        {"shell.desktop_layout", "desktop-dock"},
        {"battery.", "power"},
        {"lockscreen.", "lock-screen"},
        {"lockscreen_widgets.", "lock-screen"},
        {"nightlight.", "displays"},
        {"brightness.", "displays"},
        {"audio.", "sound"},
        {"bluetooth.", "bluetooth"},
        {"shell.time_format", "date-time"},
        {"shell.date_format", "date-time"},
        {"shell.keyboard_layout.", "keyboard"},
    }};

    // Rows a typical user changes and that have a visual control. Bar rows are keyed `bar.*.<key>`.
    constexpr auto kMainRows = std::to_array<std::string_view>({
        "shell.automount_drives", "theme.mode", "shell.desktop_layout", "theme.accent_source", "andromeda.appearance.reduce_transparency", "accessibility.text_scale", "accessibility.ui_scale",
        "theme-overrides.font.ui",
        "wallpaper.enabled", "wallpaper.fill_mode", "wallpaper.directory",
        "wallpaper.automation.enabled", "wallpaper.automation.interval_seconds",
        "brightness.enable_ddcutil", "brightness.sync_all_monitors", "brightness.automatic", "brightness.scheduled",
        "audio.enable_sounds", "audio.sound_volume", "audio.auto_switch_hdmi", "bluetooth.connect_when_enabled",
        "notification.enable_daemon", "notification.show_app_name",
        "notification.keep_dismissed_in_history", "osd.enabled", "osd.position",
        "dock.enabled", "theme-overrides.dock.icon", "dock.magnification", "dock.position", "dock.hide", "dock.show_running",
        "desktop_widgets.enabled", "andromeda.screen_corners.enabled", "desktop_icons.enabled",
        "desktop_icons.start_corner", "desktop_icons.snap_to_grid",
        "bar.*.enabled", "bar.*.position", "bar.*.hide", "bar.*.islands", "bar.*.thickness",
        "bar.*.scale", "bar.*.show_tooltip", "bar.*.start", "bar.*.center", "bar.*.end",
        "shell.launcher.layout", "shell.launcher.width",
        "shell.launcher.default_view", "shell.launcher.show_icons", "shell.launcher.app_grid",
        "shell.launcher.categories", "shell.launcher.sort_by_usage", "shell.launcher.track_usage",
        "shell.launcher.pinned",
        "andromeda.layout.mode", "andromeda.layout.gap", "andromeda.appearance.title_bar.mode", "andromeda.input.focus.follows_mouse",
        "andromeda.input.window_snapping", "andromeda.input.snap_layouts_hover", "andromeda.input.snap_groups",
        "andromeda.layout.scrolling.center_focused",
        "andromeda.layout.scrolling.center_underfull_strip", "andromeda.layout.dwindle.preserve_split",
        "andromeda.layout.master.position", "andromeda.layout.master.default_width_fraction",
        "andromeda.layout.master.new_on_top", "andromeda.layout.master.new_becomes_master",
        "andromeda.workspaces.back_and_forth", "andromeda.workspaces.empty_above", "andromeda.workspaces.per-workspace",
        "hot_corners.enabled",
        "shell.window_switcher.style", "andromeda.overview.style", "andromeda.overview.titles", "andromeda.overview.zoom",
        "shell.session.actions", "idle.behavior", "andromeda.general.optimize_background_apps",
        "andromeda.general.freeze_background_apps", "andromeda.general.freeze_hidden_apps",
        "lockscreen.enabled", "lockscreen.lock_before_suspend", "lockscreen.grace_period_seconds",
        "lockscreen.face", "lockscreen.face_on_request", "lockscreen.fingerprint", "lockscreen.theme", "lockscreen.layout", "lockscreen.clock_style",
        "lockscreen.notification_content",
        "andromeda.animation.enabled", "andromeda.animation.speed", "accessibility.high_contrast",
        "shell.window_switcher.mru", "shell.window_switcher.show_all_outputs",
        "shell.offline_mode", "location.auto_locate", "location.address",
        "weather.enabled",
        "calendar.enabled", "calendar.reminders.enabled", "control_center.calendar.show_week_numbers",
        "shell.screenshot.save_to_file", "shell.screenshot.copy_to_clipboard", "shell.screenshot.directory",
        "shell.screenshot.format", "shell.screenshot.annotate", "shell.screenshot.show_cursor",
        "shell.screenshot.freeze_screen",
        "shell.clipboard_enabled",
        "theme.shell_mode", "shell.corner_radius_scale", "shell.lang",
        "andromeda.appearance.liquid_tint", "andromeda.appearance.liquid",
        "andromeda.appearance.liquid_blur", "andromeda.appearance.glass", "andromeda.appearance.frost",
        "andromeda.appearance.edge_reflection", "shell.settings_window_translucent", 
        "theme-overrides.corner.window", "andromeda.appearance.border_width", "andromeda.appearance.shadow.enabled",
        "andromeda.appearance.blur.enabled", "andromeda.appearance.reduce_motion",
        "dock.show_trash", "dock.show_stacks", "dock.launcher_position",
        "dock.compositor_blur", "bar.*.background_opacity", "bar.*.compositor_blur",
        "nightlight.enabled", "nightlight.temperature_night",
        "audio.enable_notification_sounds", "audio.enable_volume_sounds", "audio.enable_screenshot_sounds",
        "lockscreen.owner_message", "lockscreen.wallpaper",
        "andromeda.hot_corners.top_left.enabled", "andromeda.hot_corners.top_left.action",
        "andromeda.hot_corners.top_right.enabled", "andromeda.hot_corners.top_right.action",
        "andromeda.hot_corners.bottom_left.enabled", "andromeda.hot_corners.bottom_left.action",
        "andromeda.hot_corners.bottom_right.enabled", "andromeda.hot_corners.bottom_right.action",
        "andromeda.input.cursor.follows_focus", "andromeda.appearance.title_bar.style",
        "andromeda.appearance.title_bar.button_position", "andromeda.overview.background_blur",
        "shell.window_switcher.current_workspace_only",
        "battery.warning_threshold", "battery.profile_on_ac", "battery.profile_on_battery",
        "weather.unit", "andromeda.general.mod_key",
        "shell.shadow.alpha", "lockscreen.blur_intensity", "lockscreen.tint_intensity", "shell.launcher.category_icons_only", "shell.password_style", "dock.launcher_icon",
        "shell.borders",
        "theme.pure_black_dark", "shell.app_icon_colorize", "shell.app_icon_color",
        "theme.toolkit_themes", "bluetooth.connection_notifications", "shell.time_format",
        "shell.date_format", "calendar.reminders.default_lead_minutes", "dock.magnification_scale",
        "dock.active_monitor_only", "dock.show_dots", "dock.running_bar",
        "brightness.minimum_brightness", "brightness.scheduled_day", "brightness.scheduled_night",
        "location.custom_schedule", "location.sunrise", "location.sunset",
        "shell.launcher.providers.calculator.global", "shell.launcher.providers.emoji.global", "shell.launcher.providers.panels.global",
        "shell.launcher.providers.session.global", "shell.launcher.providers.wallpaper.global", "shell.launcher.providers.windows.global",
        "shell.launcher.emoji_skin_tone", "shell.clipboard_history_max_entries", "shell.clipboard_auto_paste",
        "shell.clipboard_image_action_command", "lockscreen.allow_empty_password", "lockscreen.dnd",
        "notification.filter", "notification.history_retention_hours", "shell.screenshot.filename_pattern",
        "shell.screenshot.remember_last_region", "shell.screenshot.pipe_to_command", "shell.screenshot.pipe_command",
        "audio.enable_overdrive", "shell.avatar_path", "shell.screen_time_enabled",
        "wallpaper.automation.order", "wallpaper.directory_dark", "wallpaper.directory_light",
        "wallpaper.per_monitor_directories", "wallpaper.fill_color", "wallpaper.transition",
    });
    // Rows that share one uncaptioned card (a group starting with '~' has no caption), in the mockup's order.
    struct GroupRule {
      std::string_view path;
      std::string_view group;
    };
    constexpr auto kGroupRules = std::to_array<GroupRule>({
        {"theme.mode", "~mode"},
        {"theme.shell_mode", "~mode"},
        {"shell.desktop_layout", "desktop-layout"},
        {"theme.accent_source", "~colour"},
        {"accessibility.text_scale", "~text"},
        {"accessibility.ui_scale", "~text"},
        {"theme-overrides.font.ui", "~text"},
        {"dock.enabled", "~dock"},
        {"theme-overrides.dock.icon", "~dock"},
        {"dock.magnification", "~dock"},
        {"dock.magnification_scale", "~dock"},
        {"dock.position", "~dock"},
        {"dock.hide", "~dock"},
        {"dock.show_running", "~dock"},
        {"dock.show_dots", "~dock"},
        {"dock.running_bar", "~dock"},
        {"dock.active_monitor_only", "~dock"},
        {"dock.show_trash", "~dock"},
        {"dock.show_stacks", "~dock"},
        {"lockscreen.enabled", "~lock"},
        {"lockscreen.lock_before_suspend", "~lock"},
        {"lockscreen.grace_period_seconds", "~lock"},
        {"lockscreen.face", "unlock"},
        {"lockscreen.face_on_request", "unlock"},
        {"lockscreen.fingerprint", "unlock"},
        {"lockscreen.theme", "lock-look"},
        {"lockscreen.layout", "lock-look"},
        {"lockscreen.clock_style", "lock-look"},
        {"lockscreen.wallpaper", "lock-look"},
        {"lockscreen.owner_message", "lock-look"},
        {"lockscreen.notification_content", "lock-look"},
        {"desktop_icons.enabled", "desktop-icons"},
        {"desktop_icons.start_corner", "desktop-icons"},
        {"desktop_icons.snap_to_grid", "desktop-icons"},
        {"desktop_widgets.enabled", "desktop"},
        {"andromeda.screen_corners.enabled", "desktop"},
    });
    // Hooks are scripts the user writes; the whole Automation page is main.
    constexpr std::string_view kHookPrefix = "hooks.";
    // Rows the Date and Time page draws in its own Calendar card.
    constexpr auto kHandDrawnRows = std::to_array<std::string_view>(
        {"calendar.enabled", "calendar.reminders.enabled", "control_center.calendar.show_week_numbers"}
    );

    std::string mainRowKey(const SettingEntry& entry) {
      if (entry.path.empty()) {
        const auto* toggle = std::get_if<ToggleSetting>(&entry.control);
        return toggle != nullptr ? toggle->id : std::string{};
      }
      std::string key;
      for (std::size_t i = 0; i < entry.path.size(); ++i) {
        key += (i == 0 ? "" : ".");
        key += (i == 1 && entry.path[0] == "bar") ? std::string("*") : entry.path[i];
      }
      return key;
    }

  } // namespace

  const SettingsPage& settingsPageForEntry(const SettingEntry& entry) {
    // The lock screen editor button and the faces link have no path; they share the group of the lock rows.
    if (entry.section == SettingsSection::Security
        && (entry.group == "lock-screen" || entry.group == "~lock" || entry.group == "unlock")) {
      return *settingsPageFromId("lock-screen");
    }
    // About shows only the device (.agent/mockups/settings-d6.html §1): clipboard history is a launcher mode, app
    // priority and background activity are power use.
    if (entry.section == SettingsSection::Shell && entry.group == "clipboard") {
      return *settingsPageFromId("launcher");
    }
    if (entry.section == SettingsSection::System && entry.group == "performance") {
      return *settingsPageFromId("power");
    }
    const std::string key = settingEntryKey(entry);
    for (const auto& rule : kPageRules) {
      if (key.starts_with(rule.prefix)) {
        return *settingsPageFromId(rule.page);
      }
    }
    return settingsPageForSection(entry.section);
  }

  int settingGroupOrder(const SettingEntry& entry) {
    const std::string key = mainRowKey(entry);
    const auto it = std::ranges::find(kGroupRules, key, &GroupRule::path);
    return it == kGroupRules.end() ? -1 : static_cast<int>(it - kGroupRules.begin());
  }

  std::string_view settingGroupOverride(const SettingEntry& entry) {
    const std::string key = mainRowKey(entry);
    const auto it = std::ranges::find(kGroupRules, key, &GroupRule::path);
    return it == kGroupRules.end() ? std::string_view{} : it->group;
  }

  bool settingEntryIsExpert(const SettingEntry& entry) {
    if (entry.advanced) {
      return true;
    }
    // Editor buttons (desktop widgets, lock screen) open whole tools; they never hide in Advanced.
    if (entry.path.empty() && std::holds_alternative<ButtonSetting>(entry.control)) {
      return false;
    }
    const std::string key = mainRowKey(entry);
    return !key.starts_with(kHookPrefix) && !std::ranges::contains(kMainRows, key);
  }

  bool settingEntryShowsCaption(const SettingEntry& entry) {
    return entry.captionAlways || settingEntryIsExpert(entry);
  }

  bool settingEntryDrawnByPage(const SettingEntry& entry) {
    const bool calendarAccount =
        entry.section == SettingsSection::Calendar && entry.group == "calendar-accounts" && entry.path.empty();
    return entry.section == SettingsSection::Hooks || calendarAccount
        || std::ranges::contains(kHandDrawnRows, mainRowKey(entry));
  }

  std::span<const SettingsPage> settingsPages() { return kPages; }

  bool settingsPageHasOwnContent(std::string_view pageId) { return pageId == "wifi" || pageId == "bluetooth" || pageId == "network" || pageId == "printers" || pageId == "sound" || pageId == "mouse" || pageId == "users" || pageId == "privacy" || pageId == "problems" || pageId == "software-update"; }

  const SettingsPage* settingsPageFromId(std::string_view id) {
    if (const auto* it = std::ranges::find(kPages, id, &SettingsPage::id); it != kPages.end()) {
      return &*it;
    }
    if (const auto* alias = std::ranges::find(kAliases, id, &Alias::id); alias != kAliases.end()) {
      return settingsPageFromId(alias->page);
    }
    if (const auto section = settingsSectionFromId(id); section.has_value()) {
      return &settingsPageForSection(*section);
    }
    const std::string canonical = canonicalSettingsSectionId(id);
    return canonical == id ? nullptr : settingsPageFromId(canonical);
  }

  const SettingsPage& settingsPageForSection(SettingsSection section) {
    for (const auto& page : kPages) {
      if (settingsPageShowsSection(page, section)) {
        return page;
      }
    }
    std::abort(); // a section without a page is a table bug
  }

  bool settingsPageShowsSection(const SettingsPage& page, SettingsSection section) {
    return std::ranges::contains(page.sections, section);
  }

  bool selectedPageShows(std::string_view selectedPageId, std::string_view sectionId) {
    const auto section = settingsSectionFromId(sectionId);
    const auto* page = settingsPageFromId(selectedPageId);
    return section.has_value() && page != nullptr && settingsPageShowsSection(*page, *section);
  }

  std::string settingsPageGroupLabelKey(PageGroup group) {
    constexpr std::array<std::string_view, 6> kIds{"connectivity", "personalize", "device", "apps", "system", "more"};
    return "settings.pages.group-" + std::string(kIds[static_cast<std::size_t>(group)]);
  }

  std::string settingsPageLabelKey(const SettingsPage& page) { return "settings.pages." + std::string(page.id); }

  bool settingEntryOnPage(
      const SettingEntry& entry, std::string_view selectedPageId, std::string_view selectedBarName,
      std::string_view selectedMonitorOverride
  ) {
    const auto* page = settingsPageFromId(selectedPageId);
    if (page == nullptr || &settingsPageForEntry(entry) != page) {
      return false;
    }
    if (entry.section == SettingsSection::Bar) {
      return settingEntryMatchesBarNavigation(entry, selectedBarName, selectedMonitorOverride);
    }
    if (entry.section == SettingsSection::Dock) {
      return settingEntryMatchesDockNavigation(entry, selectedMonitorOverride);
    }
    return true;
  }

  std::string settingEntryKey(const SettingEntry& entry) {
    if (entry.path.empty()) {
      return std::string(settingsSectionId(entry.section)) + "/" + entry.title;
    }
    std::string key;
    for (const auto& part : entry.path) {
      key += key.empty() ? part : "." + part;
    }
    return key;
  }

} // namespace settings
