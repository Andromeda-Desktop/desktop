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
    constexpr std::array<S, 1> kLauncher{S::Launcher};
    constexpr std::array<S, 3> kWindows{S::Windows, S::Layout, S::Overview};
    // The input page holds keyboard and pointer options in one block until it is split.
    constexpr std::array<S, 2> kKeyboard{S::Shortcuts, S::Input};
    constexpr std::array<S, 1> kDevices{S::Devices};
    constexpr std::array<S, 1> kPower{S::Power};
    constexpr std::array<S, 1> kSetup{S::Setup};
    constexpr std::array<S, 2> kPrivacy{S::Security, S::Location};
    constexpr std::array<S, 2> kDateTime{S::DateTime, S::Calendar};
    constexpr std::array<S, 1> kLanguage{S::Language};
    constexpr std::array<S, 1> kDefaultApps{S::DefaultApps};
    constexpr std::array<S, 1> kScreenshot{S::Screenshot};
    constexpr std::array<S, 1> kServices{S::Services};
    constexpr std::array<S, 1> kPlugins{S::Plugins};
    constexpr std::array<S, 1> kAutomation{S::Hooks};
    constexpr std::array<S, 2> kAbout{S::System, S::Shell};
    constexpr std::array<S, 1> kAccessibility{S::Accessibility};
    constexpr std::array<S, 1> kKeyboardHelp{S::KeyboardHelp};
    constexpr std::array<S, 1> kHoverClick{S::HoverClick};
    constexpr std::array<S, 1> kZoom{S::Zoom};
    constexpr std::array<S, 1> kReadAloud{S::ReadAloud};
    constexpr std::array<S, 1> kLiveCaptions{S::LiveCaptions};
    constexpr std::array<S, 1> kVoiceTyping{S::VoiceTyping};
    constexpr std::array<S, 1> kTextInPictures{S::TextInPictures};

    constexpr PageGroup kConn = PageGroup::Connectivity;
    constexpr PageGroup kPers = PageGroup::Personalize;
    constexpr PageGroup kDev = PageGroup::Device;
    constexpr PageGroup kApps = PageGroup::WindowsAndApps;
    constexpr PageGroup kSys = PageGroup::System;
    constexpr PageGroup kMore = PageGroup::More;

    // IA order (.agent/mockups/settings-ia.html).
    const std::array<SettingsPage, 39> kPages{{
        {"wifi", kConn, "wifi", {}},
        {"bluetooth", kConn, "bluetooth", {}},
        {"network", kConn, "world", {}},
        {"appearance", kPers, "palette", kAppearance},
        {"wallpaper", kPers, "photo", kWallpaper},
        {"lock-screen", kPers, "lock", {}},
        {"desktop-dock", kPers, "layout-bottombar", kDesktopDock},
        {"bar", kPers, "crop-3-2", kBar},
        {"notifications", kPers, "bell", kNotifications},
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
        {"your-setup", kSys, "file-settings", kSetup},
        {"privacy", kSys, "shield-lock", kPrivacy},
        {"accessibility", kSys, "accessible", kAccessibility, true, {},
         "sticky slow bounce mouse keys dwell hover click zoom magnifier assistive"},
        {"date-time", kSys, "clock", kDateTime},
        {"language", kSys, "language", kLanguage},
        {"software-update", kSys, "download", {}},
        {"about", kSys, "info-circle", kAbout},
        {"services", kMore, "adjustments-horizontal", kServices},
        {"plugins", kMore, "puzzle", kPlugins},
        {"automation", kMore, "link", kAutomation},
        {"problems", kMore, "alert-triangle", {}},
        {"users", kSys, "user", {}, false},
        {"accessibility-keyboard", kSys, "keyboard", kKeyboardHelp, false, "accessibility"},
        {"hover-click", kSys, "focus-2", kHoverClick, false, "accessibility"},
        {"accessibility-zoom", kSys, "zoom-in", kZoom, false, "accessibility"},
        {"read-aloud", kSys, "volume", kReadAloud, false, "accessibility"},
        {"live-captions", kSys, "badge-cc", kLiveCaptions, false, "accessibility"},
        {"voice-typing", kSys, "microphone", kVoiceTyping, false, "accessibility"},
        {"text-in-pictures", kApps, "text-recognition", kTextInPictures, false, "screenshot", "ocr copy text picture"},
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
    constexpr std::array<PageRule, 18> kPageRules{{
        {"location.custom_schedule", "displays"},
        {"location.sunrise", "displays"},
        {"location.sunset", "displays"},
        {"andromeda.general.developer_diagnostics", "problems"},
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
        {"on_screen_keyboard.", "keyboard"},
    }};

    // Every row's card and place: rows show in this order on their page, and rows of one group share a card. A group
    // starting with '~' has no caption. A row that is not listed follows the listed rows of its group, or the page.
    struct RowRule {
      std::string_view key;
      std::string_view group;
      bool caption = false; // the label alone does not say what the row does
    };
    constexpr auto kRowRules = std::to_array<RowRule>({
        // Appearance
        {"theme.mode", "~mode"},
        {"theme.shell_mode", "~mode"},
        {"theme.accent_source", "~colour"},
        {"theme.pure_black_dark", "~colour"},
        {"theme.toolkit_themes", "~colour", true},
        {"theme-overrides.font.ui", "~text"},
        {"accessibility.text_scale", "~text"},
        {"accessibility.ui_scale", "~text"},
        {"andromeda.appearance.glass_tint", "glass"},
        {"andromeda.appearance.glass_blur", "glass"},
        {"andromeda.appearance.glass_lens", "glass"},
        {"andromeda.appearance.edge_reflection", "glass"},
        {"andromeda.appearance.window_glass_tint", "window-glass"},
        {"andromeda.appearance.window_glass_blur", "window-glass"},
        {"shell.settings_window_translucent", "window-glass"},
        {"shell.corner_radius_scale", "shape"},
        {"theme-overrides.corner.window", "shape"},
        {"andromeda.appearance.border_width", "shape"},
        {"shell.borders", "shape", true},
        {"andromeda.appearance.shadow.enabled", "shape"},
        {"shell.shadow.alpha", "shape"},
        {"shell.app_icon_colorize", "app-icons"},
        {"shell.app_icon_color", "app-icons"},
        {"andromeda.animation.enabled", "motion"},
        {"andromeda.animation.speed", "motion"},
        {"andromeda.appearance.reduce_motion", "motion", true},
        {"andromeda.appearance.increase_contrast", "accessibility", true},
        {"accessibility.high_contrast", "accessibility", true},
        {"andromeda.appearance.reduce_transparency", "accessibility", true},
        // Wallpaper
        {"wallpaper.picture", "~picture"},
        {"wallpaper.enabled", "~wallpaper"},
        {"wallpaper.fill_mode", "~wallpaper"},
        {"wallpaper.fill_color", "~wallpaper"},
        {"wallpaper.transition", "~wallpaper"},
        {"wallpaper.directory", "directories"},
        {"wallpaper.directory_light", "directories"},
        {"wallpaper.directory_dark", "directories"},
        {"wallpaper.per_monitor_directories", "directories"},
        {"wallpaper.automation.enabled", "slideshow"},
        {"wallpaper.automation.interval_seconds", "slideshow"},
        {"wallpaper.automation.order", "slideshow"},
        // Lock Screen
        {"lockscreen.enabled", "~lock"},
        {"lockscreen.lock_before_suspend", "~lock"},
        {"lockscreen.lock_after_screen_off", "~lock"},
        {"lockscreen.grace_period_seconds", "~lock", true},
        {"lockscreen.dnd", "~lock"},
        {"lockscreen.face", "unlock"},
        {"lockscreen.face_on_request", "unlock", true},
        {"lockscreen.fingerprint", "unlock"},
        {"lockscreen.allow_empty_password", "unlock", true},
        {"lockscreen.theme", "lock-look"},
        {"lockscreen.layout", "lock-look"},
        {"lockscreen.clock_style", "lock-look"},
        {"lockscreen.wallpaper", "lock-look", true},
        {"lockscreen.blur_intensity", "lock-look"},
        {"lockscreen.tint_intensity", "lock-look"},
        {"lockscreen.transition", "lock-look"},
        {"lockscreen.owner_message", "lock-look", true},
        {"lockscreen.notification_content", "lock-look"},
        {"lockscreen.logo", "lock-look", true},
        {"lockscreen_widgets.enabled", "lock-look"},
        {"lockscreen.greeting", "lock-greeting", true},
        {"lockscreen.greeting_text", "lock-greeting", true},
        {"lockscreen.greeting_font", "lock-greeting"},
        {"lockscreen.greeting_animation", "lock-greeting"},
        {"lockscreen.greeting_after", "lock-greeting"},
        {"lockscreen.greeting_on_startup", "lock-greeting", true},
        {"lockscreen.greeting_on_wake", "lock-greeting"},
        {"lockscreen.greeting_on_lock", "lock-greeting"},
        // Desktop and Dock
        {"shell.desktop_layout", "desktop-layout"},
        {"dock.enabled", "~dock"},
        {"dock.position", "~dock"},
        {"dock.hide", "~dock"},
        {"theme-overrides.dock.icon", "~dock"},
        {"dock.icon_size", "~dock"},
        {"dock.magnification", "~dock"},
        {"dock.magnification_scale", "~dock"},
        {"dock.active_monitor_only", "~dock"},
        {"dock.show_running", "dock-items"},
        {"dock.show_dots", "dock-items"},
        {"dock.show_stacks", "dock-items"},
        {"dock.show_trash", "dock-items"},
        {"dock.launcher_position", "dock-items"},
        {"dock.launcher_icon", "dock-items"},
        {"desktop_icons.enabled", "desktop-icons"},
        {"desktop_icons.icon_size", "desktop-icons"},
        {"desktop_icons.start_corner", "desktop-icons"},
        {"desktop_icons.stacks", "desktop-icons", true},
        {"desktop_icons.snap_to_grid", "desktop-icons"},
        {"desktop_widgets.enabled", "desktop"},
        {"andromeda.screen_corners.enabled", "desktop"},
        // Bar
        {"bar.enabled", "~bar"},
        {"bar.position", "~bar"},
        {"bar.hide", "~bar"},
        {"bar.islands", "~bar"},
        {"bar.thickness", "~bar"},
        {"bar.show_tooltip", "~bar"},
        {"bar.start", "widget-list"},
        {"bar.center", "widget-list"},
        {"bar.end", "widget-list"},
        // Notifications
        {"notification.enable_daemon", "~notifications"},
        {"notification.show_app_name", "~notifications"},
        {"notification.focus.dnd", "focus", true},
        {"notification.focus.work", "focus", true},
        {"notification.focus.personal", "focus", true},
        {"notification.focus.sleep", "focus", true},
        {"notification.focus.gaming", "focus", true},
        {"notification.keep_dismissed_in_history", "history"},
        {"notification.history_retention_hours", "history"},
        {"notification.filter", "apps"},
        {"osd.enabled", "osd"},
        // Displays
        {"nightlight.enabled", "night-light"},
        {"nightlight.temperature_night", "night-light"},
        {"nightlight.temperature_day", "night-light"},
        {"nightlight.adaptive", "night-light", true},
        {"nightlight.force", "night-light", true},
        {"location.custom_schedule", "night-light", true},
        {"location.sunset", "night-light"},
        {"location.sunrise", "night-light"},
        {"brightness.automatic", "brightness"},
        {"brightness.enable_ddcutil", "brightness", true},
        {"brightness.sync_all_monitors", "brightness"},
        {"brightness.minimum_brightness", "brightness"},
        {"brightness.scheduled", "brightness", true},
        {"brightness.scheduled_day", "brightness"},
        {"brightness.scheduled_night", "brightness"},
        // Sound
        {"audio.auto_switch_hdmi", "~sound"},
        {"audio.enable_overdrive", "~sound", true},
        {"audio.enable_sounds", "sounds"},
        {"audio.sound_volume", "sounds"},
        {"audio.enable_notification_sounds", "sounds"},
        {"audio.enable_volume_sounds", "sounds"},
        {"audio.enable_screenshot_sounds", "sounds"},
        // Battery and Power
        {"battery.warning_threshold", "battery"},
        {"battery.profile_on_ac", "battery"},
        {"battery.profile_on_battery", "battery"},
        {"idle.behavior.screen_off.battery", "on-battery"},
        {"idle.behavior.sleep.battery", "on-battery"},
        {"idle.behavior.screen_off.ac", "plugged-in"},
        {"idle.behavior.sleep.ac", "plugged-in"},
        {"idle.behavior.screen_off.always", "~idle-times"},
        {"idle.behavior.sleep.always", "~idle-times"},
        {"idle.behavior.lock", "~idle-lock"},
        {"idle.behavior.dim", "~idle-lock"},
        {"idle.on_leave", "idle", true},
        {"idle.leave_delay_seconds", "idle"},
        {"idle.wake_on_approach", "idle", true},
        {"andromeda.general.optimize_background_apps", "background-apps", true},
        {"shell.session.actions", "session-panel"},
        // Keyboard
        {"andromeda.general.mod_key", "~modifier", true},
        // Windows
        {"andromeda.layout.mode", "window-layout"},
        {"andromeda.layout.gap", "window-layout"},
        {"andromeda.layout.scrolling.center_focused", "window-layout"},
        {"andromeda.workspaces.per-workspace", "window-layout", true},
        {"andromeda.appearance.title_bar.mode", "title-bars", true},
        {"andromeda.appearance.title_bar.style", "title-bars"},
        {"andromeda.appearance.title_bar.button_position", "title-bars"},
        {"andromeda.input.window_snapping", "snapping", true},
        {"andromeda.input.snap_layouts_hover", "snapping", true},
        {"andromeda.input.snap_groups", "snapping", true},
        {"andromeda.input.focus.follows_mouse", "focus", true},
        {"andromeda.input.focus.follows_mouse_floating", "focus"},
        {"andromeda.animation.dim_unfocused.enabled", "focus"},
        {"andromeda.animation.dim_unfocused.dim", "focus"},
        {"shell.window_switcher.style", "window-switcher"},
        {"shell.window_switcher.current_workspace_only", "window-switcher"},
        {"shell.window_switcher.show_all_outputs", "window-switcher"},
        {"shell.window_switcher.mru", "window-switcher"},
        {"andromeda.overview.style", "overview"},
        {"shell.andromeda_overview_close_on_launch_enabled", "overview", true},
        {"andromeda.hot_corners.top_left.action", "hot-corners"},
        {"andromeda.hot_corners.top_right.action", "hot-corners"},
        {"andromeda.hot_corners.bottom_left.action", "hot-corners"},
        {"andromeda.hot_corners.bottom_right.action", "hot-corners"},
        // Launcher
        {"shell.launcher.layout", "~launcher"},
        {"shell.launcher.start_view", "~launcher"},
        {"shell.launcher.default_view", "~launcher"},
        {"shell.launcher.width", "~launcher"},
        {"shell.launcher.app_grid", "~launcher"},
        {"shell.launcher.show_icons", "~launcher"},
        {"shell.launcher.categories", "~launcher"},
        {"shell.launcher.category_icons_only", "~launcher"},
        {"shell.launcher.pinned", "pinned-apps"},
        {"shell.launcher.providers.calculator.global", "providers"},
        {"shell.launcher.providers.windows.global", "providers"},
        {"shell.launcher.providers.emoji.global", "providers"},
        {"shell.launcher.emoji_skin_tone", "providers"},
        {"shell.launcher.providers.wallpaper.global", "providers"},
        {"shell.launcher.providers.session.global", "providers"},
        {"shell.launcher.providers.panels.global", "providers"},
        {"shell.launcher.track_usage", "history", true},
        {"shell.launcher.sort_by_usage", "history"},
        {"shell.clipboard_enabled", "clipboard"},
        {"shell.clipboard_history_max_entries", "clipboard"},
        {"shell.clipboard_auto_paste", "clipboard", true},
        {"shell.clipboard_image_action_command", "clipboard", true},
        // Screenshots
        {"shell.screenshot.copy_to_clipboard", "screenshot-output"},
        {"shell.screenshot.save_to_file", "screenshot-output"},
        {"shell.screenshot.directory", "screenshot-output"},
        {"shell.screenshot.filename_pattern", "screenshot-output"},
        {"shell.screenshot.format", "screenshot-output"},
        {"shell.screenshot.annotate", "screenshot-annotation"},
        {"shell.screenshot.show_preview", "screenshot-annotation"},
        {"shell.screenshot.pipe_to_command", "screenshot-annotation", true},
        {"shell.screenshot.pipe_command", "screenshot-annotation"},
        {"shell.screenshot.timer", "screenshot-capture"},
        {"shell.screenshot.show_cursor", "screenshot-capture"},
        {"shell.screenshot.remember_last_region", "screenshot-capture"},
        // Keyboard
        {"on_screen_keyboard.enabled", "on-screen-keyboard", true},
        {"on_screen_keyboard.open", "on-screen-keyboard", true},
        {"on_screen_keyboard.design", "on-screen-keyboard", true},
        {"on_screen_keyboard.look", "on-screen-keyboard", true},
        // Privacy
        {"shell.password_style", "authentication"},
        {"location.auto_locate", "location", true},
        {"location.address", "location"},
        {"weather.enabled", "weather"},
        {"weather.unit", "weather"},
        {"shell.screen_time_enabled", "screen-time", true},
        {"shell.offline_mode", "network", true},
        // Date and Time
        {"calendar.dedupe_events", "calendar-reminders", true},
        {"calendar.reminders.default_lead_minutes", "calendar-reminders"},
        {"datetime.local_rtc", "clock", true},
        // Language
        {"shell.lang", "~language", true},
        // Problems
        {"andromeda.general.developer_diagnostics", "diagnostics", true},
        // Accessibility's sub-pages
        {"andromeda.input.accessibility.sticky_keys", "typing"},
        {"andromeda.input.accessibility.slow_keys", "typing"},
        {"andromeda.input.accessibility.bounce_keys", "typing"},
        {"andromeda.input.accessibility.mouse_keys", "pointer-keys"},
        {"andromeda.input.accessibility.mouse_keys_speed", "pointer-keys"},
        {"andromeda.input.accessibility.accessibility_shortcuts", "~shortcuts"},
        {"andromeda.input.accessibility.hover_click", "~hover-click"},
        {"andromeda.input.accessibility.hover_click_delay", "~hover-click"},
        {"andromeda.input.accessibility.zoom", "zoom"},
        {"andromeda.input.accessibility.zoom_style", "zoom"},
        {"andromeda.input.accessibility.zoom_level", "zoom"},
        {"andromeda.input.accessibility.zoom_pointer", "zoom-follow"},
        {"andromeda.input.accessibility.zoom_follow_caret", "zoom-follow"},
        {"andromeda.input.accessibility.zoom_follow_focus", "zoom-follow"},
        {"accessibility.mono_audio", "hearing"},
        {"accessibility.flash_screen_on_alerts", "hearing"},
    });
    // The Accessibility page in order. A row whose own page is another one shows there too.
    struct ListRule {
      std::string_view key;
      std::string_view group;
      std::string_view glyph;
    };
    constexpr auto kAccessibilityRows = std::to_array<ListRule>({
        {"andromeda.input.accessibility.screen_reader", "vision", "speakerphone"},
        {"accessibility.zoom", "vision", "zoom-in"},
        {"andromeda.input.accessibility.large_text", "vision", "zoom-scan"},
        {"accessibility.read_aloud_page", "vision", "volume"},
        {"accessibility.text_size", "vision", "text-size"},
        {"andromeda.appearance.increase_contrast", "vision", "contrast-2"},
        {"accessibility.high_contrast", "vision", "contrast-2"},
        {"andromeda.appearance.reduce_transparency", "vision", "droplet"},
        {"andromeda.appearance.reduce_motion", "motion", "git-commit"},
        {"accessibility.pointer_size", "motion", "pointer"},
        {"accessibility.live_captions_page", "hearing", "badge-cc"},
        {"accessibility.mono_audio", "hearing", "volume"},
        {"accessibility.flash_screen_on_alerts", "hearing", "bolt"},
        {"accessibility.keyboard_help","motor-speech", "keyboard"},
        {"accessibility.hover_to_click", "motor-speech", "focus-2"},
        {"accessibility.voice_typing_page", "motor-speech", "microphone"},
    });
    // Rows the Date and Time page draws in its own Formats and Calendar cards.
    constexpr auto kHandDrawnRows = std::to_array<std::string_view>(
        {"calendar.enabled", "calendar.reminders.enabled", "notes.reminders",
         "control_center.calendar.show_week_numbers", "shell.time_format", "shell.date_format", "wallpaper.picture"}
    );

    // The row's config path without the bar's name and without the display a bar or dock change is for.
    std::string rowKey(const SettingEntry& entry) {
      if (entry.path.empty()) {
        if (const auto* link = std::get_if<PageLinkSetting>(&entry.control)) {
          return link->id;
        }
        const auto* toggle = std::get_if<ToggleSetting>(&entry.control);
        return toggle != nullptr ? toggle->id : std::string{};
      }
      auto parts = std::span<const std::string>(entry.path);
      std::string key = parts.front();
      parts = parts.subspan(key == "bar" && parts.size() > 1 ? 2 : 1);
      if ((key == "bar" || key == "dock") && parts.size() > 2 && parts.front() == "monitor") {
        parts = parts.subspan(2);
      }
      for (const auto& part : parts) {
        key += "." + part;
      }
      return key;
    }

    const RowRule* rowRule(const SettingEntry& entry) {
      const auto* it = std::ranges::find(kRowRules, rowKey(entry), &RowRule::key);
      return it == kRowRules.end() ? nullptr : &*it;
    }

  } // namespace

  const SettingsPage& settingsPageForEntry(const SettingEntry& entry) {
    // The lock screen editor button and the faces link have no path; they share the group of the lock rows.
    if (entry.section == SettingsSection::Security
        && (entry.group == "lock-screen" || entry.group == "~lock" || entry.group == "unlock"
            || entry.group == "greeter")) {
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

  std::size_t settingRowPlace(const SettingEntry& entry) {
    const RowRule* rule = rowRule(entry);
    return rule == nullptr ? kUnplacedRow : static_cast<std::size_t>(rule - kRowRules.data());
  }

  std::string_view settingRowGroup(const SettingEntry& entry) {
    const RowRule* rule = rowRule(entry);
    return rule == nullptr ? std::string_view{} : rule->group;
  }

  bool settingEntryShowsCaption(const SettingEntry& entry) {
    const RowRule* rule = rowRule(entry);
    return entry.captionAlways || rule == nullptr || rule->caption;
  }

  bool settingEntryDrawnByPage(const SettingEntry& entry) {
    const bool calendarAccount =
        entry.section == SettingsSection::Calendar && entry.group == "calendar-accounts" && entry.path.empty();
    return entry.section == SettingsSection::Hooks || entry.section == SettingsSection::Setup || calendarAccount
        || std::ranges::contains(kHandDrawnRows, rowKey(entry));
  }

  std::optional<ListedRow> settingListedRow(const SettingEntry& entry, std::string_view pageId) {
    if (pageId != "accessibility") {
      return std::nullopt;
    }
    const auto* it = std::ranges::find(kAccessibilityRows, rowKey(entry), &ListRule::key);
    if (it == kAccessibilityRows.end()) {
      return std::nullopt;
    }
    return ListedRow{it->group, static_cast<std::size_t>(it - kAccessibilityRows.begin()), it->glyph};
  }

  std::span<const SettingsPage> settingsPages() { return kPages; }

  bool settingsPageHasOwnContent(std::string_view pageId) { return pageId == "wifi" || pageId == "bluetooth" || pageId == "network" || pageId == "printers" || pageId == "sound" || pageId == "mouse" || pageId == "users" || pageId == "privacy" || pageId == "problems" || pageId == "software-update" || pageId == "your-setup"; }

  bool settingsPageIsWide(std::string_view pageId) {
    return pageId == "displays" || pageId == "wallpaper" || pageId == "power";
  }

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
    if (page == nullptr) {
      return false;
    }
    if (&settingsPageForEntry(entry) != page) {
      return settingListedRow(entry, page->id).has_value();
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
