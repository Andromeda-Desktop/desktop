#include "shell/settings/settings_pages.h"

#include "shell/settings/settings_places.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <string>
#include <variant>

namespace settings {
  namespace {

    using S = SettingsSection;

    constexpr std::array<S, 4> kAppearance{S::Appearance, S::WindowStyle, S::TextScale, S::Motion};
    constexpr std::array<S, 2> kWallpaper{S::Wallpaper, S::Desktop};
    constexpr std::array<S, 1> kDisplays{S::Displays};
    constexpr std::array<S, 1> kNotifications{S::Notifications};
    constexpr std::array<S, 1> kDock{S::Dock};
    constexpr std::array<S, 3> kBar{S::Bar, S::ControlCenter, S::Panels};
    constexpr std::array<S, 1> kLauncher{S::Launcher};
    constexpr std::array<S, 3> kWindows{S::Windows, S::Layout, S::Overview};
    // The input page holds keyboard and pointer options in one block until it is split.
    constexpr std::array<S, 1> kKeyboard{S::Input};
    constexpr std::array<S, 1> kShortcuts{S::Shortcuts};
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

    constexpr PageGroup kDesk = PageGroup::Desktop;
    constexpr PageGroup kDev = PageGroup::Devices;
    constexpr PageGroup kConn = PageGroup::Connections;
    constexpr PageGroup kApps = PageGroup::WindowsAndApps;
    constexpr PageGroup kSys = PageGroup::Computer;

    // In the order of the first screen and the sidebar. A page of one part shares its id.
    constexpr std::array<SettingsPage, 26> kPages{{
        {"appearance", kDesk, "palette"},
        {"wallpaper", kDesk, "photo"},
        {"desktop-layout", kDesk, "layout-grid"},
        {"desktop-dock", kDesk, "layout-bottombar", false, "desktop-layout"},
        {"bar", kDesk, "crop-3-2", false, "desktop-layout"},
        {"lock-screen", kDesk, "lock"},
        {"displays", kDev, "device-desktop"},
        {"sound", kDev, "volume"},
        {"power", kDev, "bolt"},
        {"keyboard-mouse", kDev, "keyboard"},
        {"wifi", kConn, "wifi"},
        {"bluetooth", kConn, "bluetooth"},
        {"network", kConn, "shield"},
        {"phone-printers", kConn, "device-mobile"},
        {"windows", kApps, "app-window"},
        {"launcher", kApps, "rocket"},
        {"apps-tools", kApps, "apps"},
        {"agents", kApps, "pointer-plus"},
        {"games", kApps, "device-gamepad-2"},
        {"notifications", kApps, "bell"},
        {"users-password", kSys, "users"},
        {"privacy", kSys, "shield-lock"},
        {"accessibility", kSys, "accessible"},
        {"date-language", kSys, "clock"},
        {"updates-about", kSys, "download"},
        {"changes", kSys, "history", false},
    }};

    constexpr std::array<SettingsPart, 41> kParts{{
        {"appearance", "appearance", kAppearance},
        {"wallpaper", "wallpaper", kWallpaper},
        {"desktop-layout", "desktop-layout"},
        {"desktop-dock", "desktop-dock", kDock},
        {"bar", "bar", kBar},
        {"lock-screen", "lock-screen"},
        {"displays", "displays", kDisplays},
        {"sound", "sound"},
        {"power", "power", kPower},
        {"keyboard", "keyboard-mouse", kKeyboard},
        {"mouse", "keyboard-mouse"},
        {"shortcuts", "keyboard-mouse", kShortcuts},
        {"wifi", "wifi"},
        {"bluetooth", "bluetooth"},
        {"network", "network"},
        {"devices", "phone-printers", kDevices},
        {"printers", "phone-printers"},
        {"windows", "windows", kWindows},
        {"launcher", "launcher", kLauncher},
        {"default-apps", "apps-tools", kDefaultApps},
        {"screenshot", "apps-tools", kScreenshot, "camera"},
        {"services", "apps-tools", kServices, "history"},
        {"android", "apps-tools", {}, "device-mobile"},
        {"plugins", "apps-tools", kPlugins, "puzzle"},
        {"automation", "apps-tools", kAutomation, "bolt"},
        {"agents", "agents"},
        {"games", "games"},
        {"notifications", "notifications", kNotifications},
        {"users", "users-password"},
        {"sign-in", "users-password"},
        {"privacy", "privacy", kPrivacy},
        {"accessibility", "accessibility"},
        {"date-time", "date-language", kDateTime},
        {"language", "date-language", kLanguage},
        {"software-update", "updates-about"},
        {"about", "updates-about", kAbout},
        {"update-options", "updates-about", {}, "history"},
        {"problems", "updates-about", {}, "alert-circle"},
        {"your-setup", "updates-about", kSetup, "download"},
        {"support", "updates-about", {}, "settings"},
        {"changes", "changes"},
    }};

    // Section ids that name no part of their own: old ones, and sections that share a page.
    struct Alias {
      std::string_view id;
      std::string_view part;
    };
    constexpr std::array<Alias, 16> kAliases{{
        {"dock", "desktop-dock"},
        {"panels", "bar"},
        {"control-center", "bar"},
        {"keybinds", "shortcuts"},
        {"input", "keyboard"},
        {"security", "privacy"},
        {"location", "privacy"},
        {"accessibility-keyboard", "accessibility"},
        {"keyboard-help", "accessibility"},
        {"hover-click", "accessibility"},
        {"accessibility-zoom", "accessibility"},
        {"zoom", "accessibility"},
        {"read-aloud", "accessibility"},
        {"live-captions", "accessibility"},
        {"voice-typing", "accessibility"},
        {"text-in-pictures", "screenshot"},
    }};

    // A path prefix that moves its rows to another part; the first match wins.
    struct PartRule {
      std::string_view prefix;
      std::string_view part;
    };
    constexpr auto kPartRules = std::to_array<PartRule>({
        // The ways to unlock stand on Users and password, ahead of the rest of the lock screen's keys.
        {"lockscreen.face_on_request", "sign-in"},
        {"lockscreen.face", "sign-in"},
        {"lockscreen.fingerprint", "sign-in"},
        {"lockscreen.allow_empty_password", "sign-in"},
        {"on_screen_keyboard.", "accessibility"},
        {"widget.on_screen_keyboard.", "accessibility"},
        {"andromeda.appearance.increase_contrast", "accessibility"},
        {"andromeda.appearance.reduce_transparency", "accessibility"},
        {"andromeda.appearance.reduce_motion", "accessibility"},
        {"accessibility.high_contrast", "accessibility"},
        {"andromeda.input.touch.", "mouse"},
        {"location.custom_schedule", "displays"},
        {"location.sunrise", "displays"},
        {"location.sunset", "displays"},
        {"andromeda.general.developer_diagnostics", "problems"},
        {"andromeda.screen_corners.", "appearance"},
        {"shell.avatar_path", "users"},
        {"shell.password_style", "sign-in"},
        {"shell.lang", "language"},
        {"shell.desktop_layout", "desktop-layout"},
        {"shell.automount_drives", "services"},
        {"shell.offline_mode", "network"},
        {"shell.screen_time_enabled", "privacy"},
        {"weather.", "date-time"},
        {"battery.", "power"},
        {"lockscreen.", "lock-screen"},
        {"lockscreen_widgets.", "lock-screen"},
        // When the screen locks by itself stands with the lock screen.
        {"idle.behavior.lock", "lock-screen"},
        {"idle.behavior.dim", "lock-screen"},
        {"nightlight.", "displays"},
        {"brightness.", "displays"},
        {"audio.", "sound"},
        {"bluetooth.", "bluetooth"},
        {"shell.time_format", "date-time"},
        {"shell.date_format", "date-time"},
        {"shell.keyboard_layout.", "keyboard"},
    });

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
        {"shell.desktop_layout", "desktop-layout"},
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
        {"andromeda.appearance.edge_reflection_strength", "glass"},
        {"andromeda.appearance.window_glass_tint", "window-glass"},
        {"andromeda.appearance.window_glass_blur", "window-glass"},
        {"shell.settings_window_translucent", "window-glass"},
        {"shell.corner_radius_scale", "shape"},
        {"theme-overrides.corner.window", "shape"},
        {"andromeda.screen_corners.enabled", "shape"},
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
        // Wallpaper and icons
        {"wallpaper.picture", "~picture"},
        {"wallpaper.enabled", "~wallpaper"},
        {"wallpaper.fill_mode", "~wallpaper"},
        {"wallpaper.fill_color", "~wallpaper"},
        {"wallpaper.transition", "~wallpaper"},
        {"wallpaper.directory", "directories"},
        {"wallpaper.directory_light", "directories"},
        {"wallpaper.directory_dark", "directories"},
        {"wallpaper.per_monitor_directories", "directories"},
        {"wallpaper.live.play", "live"},
        {"wallpaper.live.pause_in_power_saver", "live"},
        {"wallpaper.live.motion", "live"},
        {"wallpaper.live.smoothness", "live"},
        {"wallpaper.automation.enabled", "slideshow"},
        {"wallpaper.automation.interval_seconds", "slideshow"},
        {"wallpaper.automation.order", "slideshow"},
        {"wallpaper.automation.morning", "slideshow"},
        {"wallpaper.automation.day", "slideshow"},
        {"wallpaper.automation.evening", "slideshow"},
        {"wallpaper.automation.night", "slideshow"},
        {"desktop_icons.enabled", "desktop-icons"},
        {"desktop_icons.icon_size", "desktop-icons"},
        {"desktop_icons.start_corner", "desktop-icons"},
        {"desktop_icons.stacks", "desktop-icons", true},
        {"desktop_icons.snap_to_grid", "desktop-icons"},
        {"desktop_widgets.enabled", "desktop"},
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
        {"lockscreen.wallpaper_directory", "lock-look", true},
        {"lockscreen.blur_intensity", "lock-look"},
        {"lockscreen.tint_intensity", "lock-look"},
        {"lockscreen.transition", "lock-look"},
        {"lockscreen.owner_message", "lock-look", true},
        {"lockscreen.notification_content", "lock-look"},
        {"lockscreen.eye", "lock-look", true},
        {"lockscreen.logo", "lock-look", true},
        {"lockscreen.logo_on_login", "lock-look", true},
        {"lockscreen_widgets.enabled", "lock-look"},
        {"lockscreen.screensaver.play", "screensaver"},
        {"lockscreen.screensaver.minutes", "screensaver"},
        {"lockscreen.screensaver.picture", "screensaver", true},
        {"lockscreen.screensaver.clock", "screensaver"},
        {"lockscreen.greeting", "lock-greeting", true},
        {"lockscreen.greeting_text", "lock-greeting", true},
        {"lockscreen.greeting_font", "lock-greeting"},
        {"lockscreen.greeting_animation", "lock-greeting"},
        {"lockscreen.greeting_after", "lock-greeting"},
        {"lockscreen.greeting_on_startup", "lock-greeting", true},
        {"lockscreen.greeting_on_wake", "lock-greeting"},
        {"lockscreen.greeting_on_lock", "lock-greeting"},
        // Dock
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
        // Network
        {"shell.offline_mode", "network", true},
        // Sign-in
        {"shell.password_style", "authentication"},
        // Privacy
        {"location.auto_locate", "location", true},
        {"location.address", "location"},
        {"shell.screen_time_enabled", "screen-time", true},
        // Date and Time
        {"calendar.dedupe_events", "calendar-reminders", true},
        {"calendar.reminders.default_lead_minutes", "calendar-reminders"},
        {"datetime.local_rtc", "clock", true},
        {"weather.enabled", "weather"},
        {"weather.unit", "weather"},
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
    // Rows a part draws by hand: the Date and time part's Formats and Calendar cards, the pictures, the pages of
    // pieces.
    constexpr auto kHandDrawnRows = std::to_array<std::string_view>(
        {"calendar.enabled", "calendar.reminders.enabled", "notes.reminders",
         "control_center.calendar.show_week_numbers", "shell.time_format", "shell.date_format", "wallpaper.picture",
         // The Dock page's pieces.
         "dock.enabled", "dock.position", "dock.hide", "theme-overrides.dock.icon", "dock.icon_size",
         "dock.magnification", "dock.magnification_scale", "dock.active_monitor_only", "dock.show_running",
         "dock.show_dots", "dock.show_stacks", "dock.show_trash", "dock.launcher_position", "dock.launcher_icon",
         // The Appearance page's.
         "theme.mode", "theme.shell_mode", "theme.accent_source", "theme.pure_black_dark", "theme.toolkit_themes",
         "theme-overrides.font.ui", "theme-overrides.corner.window", "shell.desktop_layout",
         "shell.corner_radius_scale", "shell.app_icon_colorize", "shell.app_icon_color", "shell.borders",
         "shell.shadow.alpha", "shell.settings_window_translucent", "accessibility.text_scale",
         "accessibility.ui_scale", "andromeda.appearance.glass_tint", "andromeda.appearance.glass_blur",
         "andromeda.appearance.glass_lens", "andromeda.appearance.edge_reflection",
         "andromeda.appearance.edge_reflection_strength", "andromeda.appearance.window_glass_tint",
         "andromeda.appearance.window_glass_blur", "andromeda.appearance.border_width",
         "andromeda.appearance.shadow.enabled", "andromeda.animation.enabled", "andromeda.animation.speed",
         "andromeda.screen_corners.enabled",
         // The Sound page's.
         "audio.auto_switch_hdmi", "audio.enable_overdrive", "audio.enable_sounds", "audio.enable_volume_sounds",
         "audio.enable_notification_sounds", "audio.enable_screenshot_sounds", "audio.sound_volume",
         // The Wallpaper page's.
         "wallpaper.enabled", "wallpaper.fill_mode", "wallpaper.fill_color", "wallpaper.transition",
         "wallpaper.directory", "wallpaper.directory_light", "wallpaper.directory_dark",
         "wallpaper.per_monitor_directories", "wallpaper.automation.enabled", "wallpaper.automation.interval_seconds",
         "wallpaper.automation.order", "wallpaper.automation.morning", "wallpaper.automation.day",
         "wallpaper.automation.evening", "wallpaper.automation.night", "desktop_icons.enabled",
         "desktop_icons.icon_size", "desktop_icons.start_corner", "desktop_icons.stacks", "desktop_icons.snap_to_grid",
         "desktop_widgets.enabled",
         // The Bar page's.
         "bar.enabled", "bar.position", "bar.hide", "bar.islands", "bar.thickness", "bar.show_tooltip", "bar.start",
         "bar.center", "bar.end",
         // The Lock screen page's.
         "lockscreen.enabled", "lockscreen.lock_before_suspend", "lockscreen.lock_after_screen_off",
         "lockscreen.grace_period_seconds", "lockscreen.dnd", "lockscreen.fingerprint", "lockscreen.face",
         "lockscreen.face_on_request", "lockscreen.allow_empty_password", "lockscreen.theme", "lockscreen.layout",
         "lockscreen.clock_style", "lockscreen.wallpaper", "lockscreen.wallpaper_directory",
         "lockscreen.blur_intensity", "lockscreen.tint_intensity",
         "lockscreen.transition", "lockscreen.owner_message", "lockscreen.notification_content", "lockscreen.eye",
         "lockscreen.logo", "lockscreen.logo_on_login", "lockscreen_widgets.enabled", "lockscreen.greeting",
         "lockscreen.greeting_text", "lockscreen.greeting_font",
         "lockscreen.greeting_animation", "lockscreen.greeting_after", "lockscreen.greeting_on_startup",
         "lockscreen.greeting_on_wake", "lockscreen.greeting_on_lock", "lockscreen.screensaver.play",
         "lockscreen.screensaver.minutes", "lockscreen.screensaver.picture", "lockscreen.screensaver.clock",
         // The Battery page's.
         "battery.warning_threshold", "battery.profile_on_ac", "battery.profile_on_battery",
         "idle.behavior.screen_off.battery", "idle.behavior.sleep.battery", "idle.behavior.screen_off.ac",
         "idle.behavior.sleep.ac", "idle.behavior.screen_off.always", "idle.behavior.sleep.always",
         "idle.behavior.lock", "idle.behavior.dim", "idle.on_leave", "idle.leave_delay_seconds", "nightlight.enabled",
         "nightlight.force", "nightlight.adaptive", "nightlight.temperature_night", "nightlight.temperature_day",
         "location.custom_schedule", "location.sunset", "location.sunrise", "brightness.automatic",
         "brightness.sync_all_monitors", "brightness.scheduled", "brightness.scheduled_day",
         "brightness.scheduled_night", "brightness.minimum_brightness", "brightness.enable_ddcutil",
         "andromeda.general.mod_key", "idle.wake_on_approach", "andromeda.general.optimize_background_apps",
         "shell.session.actions",
         // The Keyboard and mouse page's.
         "andromeda.input.touch.enabled",
         // The Bluetooth page's.
         "bluetooth.connect_when_enabled", "bluetooth.connection_notifications",
         // The Launcher page's; its lists follow as rows.
         "shell.launcher.layout", "shell.launcher.start_view", "shell.launcher.default_view", "shell.launcher.width",
         "shell.launcher.app_grid", "shell.launcher.show_icons", "shell.launcher.categories",
         "shell.launcher.category_icons_only", "shell.launcher.providers.calculator.global",
         "shell.launcher.providers.windows.global", "shell.launcher.providers.emoji.global",
         "shell.launcher.providers.wallpaper.global", "shell.launcher.providers.session.global",
         "shell.launcher.providers.panels.global", "shell.launcher.providers.store.global",
         "shell.launcher.emoji_skin_tone", "shell.launcher.track_usage", "shell.launcher.sort_by_usage",
         "shell.clipboard_enabled", "shell.clipboard_history_max_entries", "shell.clipboard_auto_paste",
         "shell.clipboard_image_action_command",
         // The Apps and tools page's drives and screenshots.
         "shell.automount_drives", "shell.screenshot.copy_to_clipboard", "shell.screenshot.save_to_file",
         "shell.screenshot.directory", "shell.screenshot.filename_pattern", "shell.screenshot.format",
         "shell.screenshot.annotate", "shell.screenshot.pipe_to_command", "shell.screenshot.pipe_command",
         "shell.screenshot.show_cursor", "shell.screenshot.remember_last_region",
         // The Users and password page's.
         "shell.avatar_path", "shell.password_style",
         // The Privacy page's.
         "location.auto_locate", "location.address", "shell.screen_time_enabled",
         // The Date and language page's.
         "calendar.dedupe_events", "calendar.reminders.default_lead_minutes", "weather.enabled", "weather.unit",
         "datetime.local_rtc", "shell.lang",
         // The Updates and about page's.
         "andromeda.general.developer_diagnostics",
         // The Windows page's.
         "andromeda.layout.mode", "andromeda.layout.gap", "andromeda.layout.scrolling.center_focused",
         "andromeda.workspaces.per-workspace", "andromeda.appearance.title_bar.mode",
         "andromeda.appearance.title_bar.style", "andromeda.appearance.title_bar.button_position",
         "andromeda.input.window_snapping", "andromeda.input.snap_layouts_hover", "andromeda.input.snap_groups",
         "andromeda.input.focus.follows_mouse", "andromeda.input.focus.follows_mouse_floating",
         "andromeda.animation.dim_unfocused.enabled", "andromeda.animation.dim_unfocused.dim",
         "shell.window_switcher.style", "shell.window_switcher.current_workspace_only",
         "shell.window_switcher.show_all_outputs", "shell.window_switcher.mru", "andromeda.overview.style",
         "shell.andromeda_overview_close_on_launch_enabled", "andromeda.hot_corners.top_left.action",
         "andromeda.hot_corners.top_right.action", "andromeda.hot_corners.bottom_left.action",
         "andromeda.hot_corners.bottom_right.action",
         // On the Network page.
         "shell.offline_mode"}
    );

    const RowRule* rowRule(const SettingEntry& entry) {
      const auto* it = std::ranges::find(kRowRules, settingRowKey(entry), &RowRule::key);
      return it == kRowRules.end() ? nullptr : &*it;
    }

  } // namespace

  std::string settingRowKey(const SettingEntry& entry) {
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

  const SettingsPart& settingsPartForEntry(const SettingEntry& entry) {
    if (entry.section == SettingsSection::Security && entry.group == "unlock") {
      return *settingsPartFromId("sign-in");
    }
    // The lock screen editor button has no path; it shares the group of the lock rows.
    if (entry.section == SettingsSection::Security
        && (entry.group == "lock-screen" || entry.group == "~lock" || entry.group == "greeter")) {
      return *settingsPartFromId("lock-screen");
    }
    // About shows only the device (.agent/mockups/settings-d6.html §1): clipboard history is a launcher mode, app
    // priority and background activity are power use.
    if (entry.section == SettingsSection::Shell && entry.group == "clipboard") {
      return *settingsPartFromId("launcher");
    }
    if (entry.section == SettingsSection::System && entry.group == "performance") {
      return *settingsPartFromId("power");
    }
    // The button that forgets the counted time has no path; it stands with the switch.
    if (entry.section == SettingsSection::System && entry.group == "screen-time") {
      return *settingsPartFromId("privacy");
    }
    const std::string key = settingEntryKey(entry);
    for (const auto& rule : kPartRules) {
      if (key.starts_with(rule.prefix)) {
        return *settingsPartFromId(rule.part);
      }
    }
    return settingsPartForSection(entry.section);
  }

  const SettingsPage& settingsPageForEntry(const SettingEntry& entry) {
    return *settingsPageFromId(settingsPartForEntry(entry).page);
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

  const SettingsPart* settingsPartForTarget(
      std::string_view highlight, std::string_view section, std::span<const SettingEntry> registry
  ) {
    std::string_view target = section;
    if (const auto* place = settingsPlaceFromId(highlight); place != nullptr) {
      target = place->part;
    } else if (const auto row = std::ranges::find(registry, highlight, settingEntryKey);
               !highlight.empty() && row != registry.end()) {
      target = settingsPartForEntry(*row).id;
    }
    return settingsPartFromId(target);
  }

  bool settingEntryDrawnByPage(const SettingEntry& entry) {
    // The calendar's buttons: its accounts, and where the events are kept.
    const bool calendarButton = entry.section == SettingsSection::Calendar && entry.path.empty();
    return entry.section == SettingsSection::Hooks
        || entry.section == SettingsSection::Setup
        || calendarButton
        // The Lock screen page's two buttons. The one that copies the look to the login screen stands with its switch.
        || (entry.section == SettingsSection::Security
            && entry.path.empty()
            && entry.group != "greeter"
            && settingsPartForEntry(entry).id == "lock-screen")
        // The Launcher page's: a cleared history, and clipboard storage that needs a hand.
        || (entry.path.empty() && settingsPartForEntry(entry).id == "launcher")
        // The Launcher page's nicknames and quick links open from a row of its own.
        || (entry.section == SettingsSection::Launcher && entry.group == "short-names")
        // All of the Accessibility page's.
        || settingsPartForEntry(entry).id == "accessibility"
        // Text in pictures stands under the screenshots.
        || entry.section == SettingsSection::TextInPictures
        // All of the Notifications page's, the rows of each focus with them.
        || entry.section == SettingsSection::Notifications
        // The button of the widgets' editor.
        || (entry.section == SettingsSection::Desktop && entry.path.empty())
        || (entry.path.size() == 4 && entry.path[0] == "wallpaper" && entry.path[1] == "monitor")
        // The Battery page's links, and a warning level for each mouse or headset.
        || (entry.section == SettingsSection::System && entry.path.empty() && entry.group == "performance")
        || (entry.path.size() == 4 && entry.path[0] == "battery" && entry.path[1] == "device")
        // The Privacy page's: the counted screen time.
        || (entry.section == SettingsSection::System && entry.path.empty() && entry.group == "screen-time")
        || std::ranges::contains(kHandDrawnRows, settingRowKey(entry));
  }

  std::span<const SettingsPage> settingsPages() { return kPages; }

  std::span<const SettingsPart> settingsParts() { return kParts; }

  std::vector<const SettingsPart*> settingsPartsOf(std::string_view pageId) {
    std::vector<const SettingsPart*> parts;
    for (const auto& part : kParts) {
      if (part.page == pageId) {
        parts.push_back(&part);
      }
    }
    return parts;
  }

  bool settingsPartHasOwnContent(std::string_view partId) {
    constexpr std::array<std::string_view, 33> kOwn{
        "desktop-layout",
        "accessibility", "screenshot", "notifications", "launcher",  "lock-screen",     "bar",      "appearance",
        "wallpaper",     "about",      "wifi",          "bluetooth", "network",         "printers", "sound",
        "mouse",         "users",      "sign-in",       "privacy",   "software-update", "problems", "changes",
        "power",         "windows",    "keyboard",      "shortcuts", "displays",
        "your-setup",    "games",           "android",   "update-options", "support",         "agents",
    };
    return std::ranges::contains(kOwn, partId);
  }

  const SettingsPage* settingsPageFromId(std::string_view id) {
    if (const auto* it = std::ranges::find(kPages, id, &SettingsPage::id); it != kPages.end()) {
      return &*it;
    }
    const auto* part = settingsPartFromId(id);
    return part != nullptr ? settingsPageFromId(part->page) : nullptr;
  }

  const SettingsPart* settingsPartFromId(std::string_view id) {
    if (const auto* it = std::ranges::find(kParts, id, &SettingsPart::id); it != kParts.end()) {
      return &*it;
    }
    if (const auto* alias = std::ranges::find(kAliases, id, &Alias::id); alias != kAliases.end()) {
      return settingsPartFromId(alias->part);
    }
    if (const auto section = settingsSectionFromId(id); section.has_value()) {
      return &settingsPartForSection(*section);
    }
    const std::string canonical = canonicalSettingsSectionId(id);
    return canonical == id ? nullptr : settingsPartFromId(canonical);
  }

  const SettingsPart& settingsPartForSection(SettingsSection section) {
    for (const auto& part : kParts) {
      if (std::ranges::contains(part.sections, section)) {
        return part;
      }
    }
    // A page drawn by hand lists no sections: the one with its name is its own.
    if (const auto* named = std::ranges::find(kParts, settingsSectionId(section), &SettingsPart::id); named != kParts.end()) {
      return *named;
    }
    if (const auto* alias = std::ranges::find(kAliases, settingsSectionId(section), &Alias::id);
        alias != kAliases.end()) {
      return *settingsPartFromId(alias->part);
    }
    // A new section that has no place yet still shows, with the services of Apps and tools.
    return *settingsPartFromId("services");
  }

  bool settingsPageHasPart(std::string_view pageId, std::string_view partId) {
    const auto* part = std::ranges::find(kParts, partId, &SettingsPart::id);
    return part != kParts.end() && part->page == pageId;
  }

  bool settingsPartShows(std::string_view partId, std::string_view sectionId) {
    const auto section = settingsSectionFromId(sectionId);
    const auto* part = settingsPartFromId(partId);
    return section.has_value() && part != nullptr && std::ranges::contains(part->sections, *section);
  }

  std::string settingsPageGroupLabelKey(PageGroup group) {
    constexpr std::array<std::string_view, kPageGroupCount> kIds{
        "desktop", "devices", "connections", "apps", "computer"
    };
    return "settings.pages.group-" + std::string(kIds[static_cast<std::size_t>(group)]);
  }

  std::string settingsPageLabelKey(const SettingsPage& page) { return "settings.pages." + std::string(page.id); }

  std::string settingsPartLabelKey(const SettingsPart& part) { return "settings.parts." + std::string(part.id); }

  std::string settingsPartTitleKey(const SettingsPart& part) {
    return part.id == part.page ? settingsPageLabelKey(*settingsPageFromId(part.page)) : settingsPartLabelKey(part);
  }

  bool settingEntryOnPart(
      const SettingEntry& entry, std::string_view partId, std::string_view selectedBarName,
      std::string_view selectedMonitorOverride
  ) {
    if (settingsPartForEntry(entry).id != partId) {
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

  bool settingEntryOnPage(
      const SettingEntry& entry, std::string_view pageId, std::string_view selectedBarName,
      std::string_view selectedMonitorOverride
  ) {
    const auto& part = settingsPartForEntry(entry);
    return part.page == pageId && settingEntryOnPart(entry, part.id, selectedBarName, selectedMonitorOverride);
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
