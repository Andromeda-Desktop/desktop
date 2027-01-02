// Round-trip + golden tests for the declarative config schema.
//
// The schema is now the single source for both serialize (config_export::serialize →
// writeTable) and parse (parseConfigTable → readInto), so there is no legacy code
// to compare against. What still earns its keep:
//   - read inverse: readInto(writeTable(x)) == x for every section: the schema's
//                    read and write are mutual inverses (catches a field whose read
//                    key != write key, or a lossy codec).
//   - bar golden: config_export::serialize(probe)["bar"] stays byte-identical to a captured
//                    reference (locks the resolve-and-flatten monitor-override emit).
//   - clamp goldens: pin parse-time range behavior.

#include "alerts/battery_settings.h"
#include "bar/bar_settings_schema.h"
#include "dbus/bluetooth/bluetooth_settings.h"
#include "pipewire/audio_settings_schema.h"
#include "security/storage_settings_schema.h"
#include "system/system_settings.h"
#include "system/brightness_settings.h"
#include "system/location_settings.h"
#include "system/night_light_settings.h"
#include "system/weather_settings.h"
#include "bar/bar_widget_config.h"
#include "calendar/calendar_settings_schema.h"
#include "config/accessibility_settings.h"
#include "capture/screenshot_settings.h"
#include "control_center/control_center_settings_schema.h"
#include "lockscreen/lockscreen_settings_schema.h"
#include "config/config_export.h"
#include "auth/sign_in_settings.h"
#include "clipboard/clipboard_settings.h"
#include "config/config_types.h"
#include "config/locale_settings.h"
#include "config/look_settings.h"
#include "config/schema/config_schema.h"
#include "config/schema/config_sections.h"
#include "config/schema/engine.h"
#include "config/schema/ranges.h"
#include "config/theme_settings.h"
#include "core/input/key_chord.h"
#include "desktop_icons/desktop_icons_settings.h"
#include "dock/dock_settings.h"
#include "idle/idle_action.h"
#include "hooks/hook_settings.h"
#include "idle/idle_settings.h"
#include "notes/notes_settings.h"
#include "launcher/launcher_settings_schema.h"
#include "notification/notification_settings.h"
#include "protocols/toml.h"
#include "scripting/plugins_config.h"
#include "session/session_settings.h"
#include "shell/hot_corners/hot_corners_settings.h"
#include "shell/osd/osd_settings.h"
#include "shell/osk/osk_settings.h"
#include "shell/switcher/window_switcher_settings.h"
#include "util/plugin_id.h"
#include "capture/picture_text_settings.h"
#include "dbus/mpris/mpris_settings.h"
#include "shell/greeter/greeter_sync_settings.h"
#include "shell/panel/panel_settings.h"
#include "wallpaper/wallpaper_settings.h"
#include "widgets/placed_widgets.h"
#include "widgets/plugin_setting_specs.h"
#include "tests/test_main.h"

#include <algorithm>
#include <optional>
#include <print>
#include <set>
#include <sstream>
#include <string>

using namespace andromeda::config::schema;

using scripting::pluginsSchema;

namespace {

  int g_failures = 0;

  void fail(const std::string& message) {
    std::println(stderr, "config_schema_roundtrip: FAIL: {}", message);
    ++g_failures;
  }

  // Mirror of ConfigService::formatToml so serialized output matches exactly.
  std::string formatToml(const toml::table& table) {
    std::ostringstream out;
    out << toml::toml_formatter{
        table, toml::toml_formatter::default_flags & ~toml::format_flags::allow_literal_strings
    };
    return out.str();
  }

  void checkPluginSourceNameValidation() {
    const std::string valid[] = {"official", "my-repo", "team.plugins", "repo_2", "A1"};
    for (const auto& name : valid) {
      if (!isValidPluginSourceName(name)) {
        fail("plugins: rejected valid source name " + name);
      }
    }

    const std::string invalid[] = {"", ".", "..", "../repo", "repo/name", "repo name", "-repo", "_repo"};
    for (const auto& name : invalid) {
      if (isValidPluginSourceName(name)) {
        fail("plugins: accepted invalid source name " + name);
      }
    }

    const toml::table root = toml::parse(R"(
enabled = ["me/hello", "../bad", "missing-slash", "me/foo/bar"]

[[source]]
name = "good-repo"
kind = "git"
location = "https://example.invalid/good"

[[source]]
name = "../bad"
kind = "git"
location = "https://example.invalid/bad"
)");

    PluginsConfig plugins;
    Diagnostics diag;
    readInto(root, plugins, pluginsSchema(), "plugins", diag);
    if (plugins.sources.size() != 1 || plugins.sources[0].name != "good-repo") {
      fail("plugins: schema did not keep only valid source names");
    }
    if (plugins.enabled.size() != 1 || plugins.enabled[0] != "me/hello") {
      fail("plugins: schema did not keep only valid enabled plugin ids");
    }
    bool sawWarning = false;
    bool sawEnabledWarning = false;
    for (const auto& entry : diag.entries) {
      if (entry.severity == Diagnostics::Severity::Warning && entry.path == "plugins.source.name") {
        sawWarning = true;
      }
      if (entry.severity == Diagnostics::Severity::Warning && entry.path == "plugins.enabled") {
        sawEnabledWarning = true;
      }
    }
    if (!sawWarning) {
      fail("plugins: schema did not warn for invalid source name");
    }
    if (!sawEnabledWarning) {
      fail("plugins: schema did not warn for invalid enabled plugin id");
    }
  }

  void checkIdleActionResolution() {
    const IdleBehavior screenOff{
        .name = "screen-off",
        .enabled = true,
        .timeoutSeconds = 60,
        .action = "screen_off",
        .command = {},
        .resumeCommand = "notify-send resumed",
    };
    const ResolvedIdleBehavior resolvedScreenOff = resolveIdleBehaviorActions(screenOff);
    if (resolvedScreenOff.idleAction.kind != IdleActionKind::ScreenOff) {
      fail("idle: screen_off did not resolve to native screen-off");
    }
    if (resolvedScreenOff.resumeAction.kind != IdleActionKind::ScreenOn) {
      fail("idle: screen_off did not retain native screen-on with a custom resume command");
    }
    if (resolvedScreenOff.resumeCommand != screenOff.resumeCommand) {
      fail("idle: screen_off did not retain its additional resume command");
    }

    const IdleBehavior hibernate{.name = "hibernate", .enabled = true, .timeoutSeconds = 600, .action = "hibernate"};
    if (resolveIdleBehaviorActions(hibernate).idleAction.kind != IdleActionKind::Hibernate) {
      fail("idle: hibernate did not resolve to native hibernate");
    }

    const IdleBehavior custom{
        .name = "custom",
        .enabled = true,
        .timeoutSeconds = 60,
        .action = "command",
        .command = "notify-send idle",
        .resumeCommand = "notify-send resumed",
    };
    const ResolvedIdleBehavior resolvedCustom = resolveIdleBehaviorActions(custom);
    if (resolvedCustom.idleAction.kind != IdleActionKind::Command
        || resolvedCustom.idleAction.command != custom.command) {
      fail("idle: custom command did not resolve to its configured idle command");
    }
    if (resolvedCustom.resumeAction.kind != IdleActionKind::None) {
      fail("idle: custom command gained an implicit native resume action");
    }
    if (resolvedCustom.resumeCommand != custom.resumeCommand) {
      fail("idle: custom command did not retain its configured resume command");
    }
  }

  // [idle] is a feature's table at the root of the file: it is read, written and checked like a member section.
  void checkRootFeatureSection() {
    const SectionSpec* spec = findSection("idle");
    if (spec == nullptr) {
      fail("idle: the root feature has no row in sections()");
      return;
    }
    const auto table = toml::parse(R"(
leave_delay_seconds = 45
not_a_setting = true
)");
    Config config;
    Diagnostics diag;
    spec->read(table, config, diag);
    if (idleSettings(config).leaveDelaySeconds != 45) {
      fail("idle: a root feature's table was not read");
    }
    if (spec->write(config)["leave_delay_seconds"].value<std::int64_t>() != 45) {
      fail("idle: a root feature's table was not written");
    }
    std::vector<std::string> unknown;
    spec->collectUnknown(table, unknown);
    if (unknown != std::vector<std::string>{"idle.not_a_setting"}) {
      fail("idle: a root feature's unknown key was not reported");
    }
  }

  void checkPluginIdValidation() {
    const std::string valid[] = {"noctalia/screen_recorder", "me/hello", "Team/repo_2", "a/b.c-d"};
    for (const auto& id : valid) {
      if (!scripting::isValidPluginId(id)) {
        fail("plugins: rejected valid plugin id " + id);
      }
      if (!scripting::pluginSubdirFromId(id).has_value()) {
        fail("plugins: did not derive subdir for valid plugin id " + id);
      }
    }

    const std::string invalid[] = {"",           "hello",  "me/",       "/hello", "me/foo/bar", "me/../hello",
                                   "me/foo bar", "../foo", "me/.hidden"};
    for (const auto& id : invalid) {
      if (scripting::isValidPluginId(id)) {
        fail("plugins: accepted invalid plugin id " + id);
      }
      if (scripting::pluginSubdirFromId(id).has_value()) {
        fail("plugins: derived subdir for invalid plugin id " + id);
      }
    }

    // Canonical entry ids gate host construction and state-store scoping, so the
    // shapes that must not slip through are the near-misses: no colon, extra colons,
    // and an empty or malformed entry segment.
    const std::string validEntries[] = {
        "noctalia/screen_recorder:widget", "me/hello:a", "Team/repo_2:entry-1", "a/b.c-d:e.f"
    };
    for (const auto& id : validEntries) {
      if (!scripting::isValidPluginEntryId(id)) {
        fail("plugins: rejected valid entry id " + id);
      }
    }

    const std::string invalidEntries[] = {
        "",          "me/hello",   "me/hello:",   ":widget",          "me/hello:a:b",
        "mehello:a", "me/hello:.", "me/hello:..", "me/hello:wid get", "me/foo/bar:a",
    };
    for (const auto& id : invalidEntries) {
      if (scripting::isValidPluginEntryId(id)) {
        fail("plugins: accepted invalid entry id " + id);
      }
    }
  }

  // A fully-specified bar with a fully-specified monitor override. Every override
  // optional is set so the resolve-and-flatten write round-trips back into the
  // same override on read (a partial override would come back fully resolved).
  BarConfig makeProbeBar() {
    BarConfig bar;
    bar.name = "default";
    bar.position = "bottom";
    bar.enabled = false;
    bar.hide = shell::ChromeHiding::Always;
    bar.thickness = 44;
    bar.compositorBlur = false;
    bar.borderWidth = 2.0F;
    bar.radiusTopLeft = 4;
    bar.radiusTopRight = 6;
    bar.radiusBottomLeft = 8;
    bar.radiusBottomRight = 10;
    bar.marginEnds = 100;
    bar.marginEdge = 5;
    bar.actions = {{"middle", "none"}, {"right", "media toggle"}};
    bar.padding = 12;
    bar.widgetSpacing = 8;
    bar.shadow = false;
    bar.capsuleThickness = 0.5F;
    bar.scale = 2.0F;
    bar.startWidgets = {"launcher"};
    bar.centerWidgets = {"clock", "weather"};
    bar.endWidgets = {"battery"};
    bar.widgetCapsuleRadius = 12.0;
    bar.showTooltip = false;
    BarCapsuleGroupStyle group;
    group.id = "grp1";
    group.members = {"clock", "weather"};
    group.fill = colorSpecFromConfigString("#222324");
    group.borderSpecified = true;
    group.border = colorSpecFromConfigString("#333435");
    group.borderWidth = 3.0F;
    group.foreground = colorSpecFromConfigString("#444546");
    group.padding = 20.0F;
    group.radius = 14.0F;
    group.opacity = 0.8F;
    group.accordion = true;
    group.accordionDirection = BarAccordionDirection::Start;
    group.widgetSpacing = 10;
    bar.widgetCapsuleGroups = {group};

    BarMonitorOverride ovr;
    ovr.match = "DP-1";
    ovr.position = "top";
    ovr.enabled = true;
    ovr.hide = shell::ChromeHiding::Never;
    ovr.thickness = 50;
    ovr.compositorBlur = true;
    ovr.borderWidth = 3.0F;
    ovr.radiusTopLeft = 1;
    ovr.radiusTopRight = 2;
    ovr.radiusBottomLeft = 3;
    ovr.radiusBottomRight = 4;
    ovr.marginEnds = 70;
    ovr.marginEdge = 9;
    ovr.padding = 11;
    ovr.widgetSpacing = 7;
    ovr.shadow = true;
    ovr.capsuleThickness = 0.25F;
    ovr.scale = 1.5F;
    ovr.startWidgets = std::vector<std::string>{"tray"};
    ovr.centerWidgets = std::vector<std::string>{"media"};
    ovr.endWidgets = std::vector<std::string>{"volume"};
    ovr.showTooltip = true;
    BarCapsuleGroupStyle ogroup;
    ogroup.id = "ogrp";
    ogroup.members = {"volume"};
    ogroup.fill = colorSpecFromConfigString("#f1f2f3");
    ogroup.borderSpecified = true;
    ogroup.border = colorSpecFromConfigString("#0f0e0d");
    ogroup.borderWidth = 1.5F;
    ogroup.foreground = colorSpecFromConfigString("#0c0b0a");
    ogroup.padding = 18.0F;
    ogroup.radius = 9.0F;
    ogroup.opacity = 0.6F;
    ovr.widgetCapsuleGroups = std::vector<BarCapsuleGroupStyle>{ogroup};
    ovr.widgetCapsuleRadius = 30.0;
    bar.monitorOverrides = {ovr};
    return bar;
  }

  // Build a config whose migrated sections hold non-default values, so parity
  // checks exercise real serialization rather than all-defaults.
  Config makeProbe() {
    Config c;
    c.features.get<AudioConfig>() = AudioConfig{
        .enableOverdrive = true,
        .enableSounds = true,
        .enableVolumeSounds = false,
        .enableNotificationSounds = false,
        .enableScreenshotSounds = false,
        .soundVolume = 0.73F,
    };
    c.features.get<WeatherConfig>() = WeatherConfig{false, "imperial"};
    c.features.get<OsdConfig>().enabled = false;
    c.features.get<LockscreenConfig>() = LockscreenConfig{
        .lockBeforeSuspend = false,
        .lockAfterScreenOff = false,
        .dnd = true,
        .gracePeriodSeconds = 3,
        .transitions = {LockscreenTransition::Disc, LockscreenTransition::Zoom},
        .blurIntensity = 0.6F,
        .tintIntensity = 0.25F,
    };
    c.features.get<NightLightConfig>() = NightLightConfig{true, true, 6000, 3500}; // gap satisfied
    LocationConfig& location = c.features.get<LocationConfig>();
    location.autoLocate = true;
    location.address = "Berlin";
    location.customSchedule = true;
    location.sunset = "20:30";
    location.sunrise = "06:15";
    c.features.get<NotificationSettings>() = NotificationSettings{
        .enableDaemon = false,
        .showAppName = false,
        .historyRetentionHours = 48,
        .filters = {NotificationFilter{
            .name = "discord",
            .enabled = true,
            .match = "discord",
            .showToast = false,
            .saveHistory = false,
            .playSound = false,
            .allowPermanent = false,
            .allowedUrgencies = {"normal", "critical"},
        }},
    };
    DesktopIconsConfig& desktopIcons = c.features.get<DesktopIconsConfig>();
    desktopIcons.enabled = true;
    desktopIcons.startCorner = DesktopIconsCorner::TopRight;
    desktopIcons.iconSize = 80;
    desktopIcons.stacks = true;
    desktopIcons.snapToGrid = false;
    DockSettings& dock = c.features.get<DockSettings>();
    dock.enabled = true;
    dock.position = DockEdge::Left;
    dock.launcherPosition = DockLauncherPosition::None;
    dock.pinned = {"firefox.desktop"};
    dock.monitorOverrides = {DockMonitorOverride{
        .tableName = "laptop",
        .match = "eDP-1",
        .enabled = false,
        .position = DockEdge::Left,
        .iconSize = 36,
        .hide = shell::ChromeHiding::Always,
        .launcherPosition = DockLauncherPosition::End,
        .pinned = std::vector<std::string>{"org.gnome.Nautilus.desktop"},
    }};
    BrightnessConfig& brightness = c.features.get<BrightnessConfig>();
    brightness.enableDdcutil = true;
    brightness.ddcutilIgnoreMmids = {"ABC123"};
    brightness.scheduled = true;
    brightness.scheduledNight = 0.25F;
    brightness.monitorOverrides = {
        {"DP-1", BrightnessBackendPreference::Ddcutil, std::nullopt, 7},
        {"eDP-1", std::nullopt, "intel_backlight", std::nullopt, 0.8F, 0.3F},
    };
    c.features.get<BatteryConfig>().warningThreshold = 15;
    c.features.get<BatteryConfig>().deviceThresholds = {{"BAT0", 10}, {"hidpp:1", 25}};
    c.features.get<BluetoothConfig>().connectWhenEnabled = true;
    ControlCenterConfig& controlCenter = c.features.get<ControlCenterConfig>();
    controlCenter.calendarTab.showEventsCard = false;
    controlCenter.calendarTab.showWeekNumbers = true;
    controlCenter.calendarTab.nepaliCalendar = true;
    CalendarConfig& calendar = c.features.get<CalendarConfig>();
    calendar.enabled = true;
    calendar.dedupeEvents = true;
    calendar.reminders.enabled = false;
    calendar.reminders.defaultLeadMinutes = 25;
    c.features.get<NotesConfig>().reminders = false;
    calendar.accounts = {
        {"acc1", "google", "Work", "#ff0000", "", "", "", {}},
        {"acc2",
         "caldav",
         "Home",
         "",
         "custom",
         "https://dav.example.com/remote.php/dav/",
         "user",
         {"personal"},
         CalendarCredentialSource::File,
         "/run/agenix/noctalia-caldav"},
    };
    c.features.get<HooksConfig>().commands[0] = {"notify-send hi"};
    c.features.get<HooksConfig>().commands[2] = {"cmd-a", "cmd-b"};
    // Explicit normalized actions so normalizeIdleBehaviorAction is a no-op on read.
    c.features.get<IdleSettings>().behaviors = {
        {"dim", true, 60, "lock", "", "", true},
        {"off", false, 300, "screen_off", "", "", true, 30},
    };
    auto& wallpaper = c.features.get<WallpaperConfig>();
    wallpaper.enabled = false;
    wallpaper.fillColor = colorSpecFromConfigString("#ff8800");
    wallpaper.transitions = {WallpaperTransition::Wipe, WallpaperTransition::Zoom};
    wallpaper.directory = "/srv/wallpapers"; // absolute: expandUserPath leaves it unchanged
    wallpaper.automation.enabled = true;
    wallpaper.automation.intervalSeconds = 30;
    wallpaper.automation.order = WallpaperAutomationConfig::Order::TimeOfDay;
    wallpaper.automation.morning = "/pictures/morning.jpg";
    wallpaper.automation.day = "/pictures/day.jpg";
    wallpaper.automation.evening = "/pictures/evening.jpg";
    wallpaper.automation.night = "/pictures/night.jpg";
    wallpaper.monitorOverrides = {
        {"DP-1", true, colorSpecFromConfigString("#00ff00"), std::string("/srv/wp1"), std::nullopt, std::nullopt},
    };
    c.features.get<AccessibilityConfig>().uiScale = 1.25F;
    c.shell.features.get<LookSettings>().borders = false;
    c.shell.features.get<LocaleSettings>().lang = "en_US";
    c.shell.features.get<LocaleSettings>().timeFormat = "{:%H:%M:%S}";
    c.shell.features.get<SignInSettings>().passwordMaskStyle = PasswordMaskStyle::RandomIcons;
    c.shell.features.get<ClipboardSettings>().historyMaxEntries = 80;
    c.shell.features.get<ClipboardSettings>().autoPaste = ClipboardAutoPasteMode::CtrlV;
    c.features.get<StorageConfig>().keySource = StorageKeySource::File;
    c.features.get<StorageConfig>().keyFile = "/run/agenix/noctalia-storage-key";
    c.shell.features.get<SignInSettings>().avatarPath = "/home/u/face.png";
    c.shell.features.get<LookSettings>().settingsWindowTranslucent = true;
    c.shell.features.get<ShellPanelConfig>().controlCenterPlacement = PanelPlacement::Attached; // Keep an explicit join across a round trip.
    auto& launcher = c.shell.features.get<LauncherSettings>();
    launcher.layout = LauncherLayout::Simple;
    launcher.width = 680;
    launcher.defaultView = LauncherDefaultView::Categories;
    launcher.categories = false;
    launcher.categoryIconsOnly = true;
    launcher.trackUsage = false;
    launcher.sortByUsage = false;
    DmenuEntryConfig notifyDmenu;
    notifyDmenu.id = "notify";
    notifyDmenu.exec = std::string("notify-send \"{query}\"");
    notifyDmenu.prefix = std::string("/notify");
    notifyDmenu.label = std::string("Notify");
    notifyDmenu.glyph = std::string("bell");
    notifyDmenu.freeform = true;
    launcher.dmenu.entries = {notifyDmenu};
    launcher.providers = {
        LauncherProviderConfig{"session", "s", true}, LauncherProviderConfig{"wallpaper", "w"}
    };
    auto& windowSwitcher = c.shell.features.get<WindowSwitcherSettings>();
    windowSwitcher.style = WindowSwitcherStyle::Compact;
    windowSwitcher.mru = true;
    c.shell.features.get<MprisConfig>().blacklist = {"firefox"};
    auto& screenshot = c.shell.features.get<ScreenshotSettings>();
    screenshot.directory = "/shots";
    screenshot.pipeToCommand = true;
    screenshot.appendModeSuffix = false;
    screenshot.format = ScreenshotFormat::Webp;
    c.shell.features.get<PictureTextConfig>().keepLineBreaks = false;
    c.shell.features.get<PictureTextConfig>().selectInViewer = false;
    auto& session = c.shell.features.get<SessionSettings>();
    session.actions = {
        SessionAction{
            "lock",
            true,
            std::nullopt,
            std::string("Lock"),
            std::string("lock"),
            SessionActionButtonVariant::Primary,
            parseKeyChordSpec("Ctrl+l"),
        },
        SessionAction{
            "shutdown", false, std::nullopt, std::nullopt, std::nullopt, SessionActionButtonVariant::Destructive,
            std::nullopt
        },
    };
    session.power.suspend = "zzz";
    session.power.reboot = "sudo -n reboot";
    session.power.shutdown = "sudo -n poweroff";
    c.features.get<ThemeConfig>().mode = ThemeMode::Light;
    c.features.get<ThemeConfig>().shellMode = ShellThemeMode::Auto;
    c.features.get<AccessibilityConfig>().uiScale = 1.25F;
    c.features.get<AccessibilityConfig>().highContrast = true;
    c.features.get<OnScreenKeyboardConfig>() = {
        .enabled = false, .design = "pocket", .look = "clear", .open = OnScreenKeyboardOpen::Click
    };

    HotCornersConfig& hotCorners = c.features.get<HotCornersConfig>();
    hotCorners.enabled = true;
    hotCorners.topLeft = {.action = "launcher", .command = ""};
    hotCorners.bottomRight = {.action = "command", .command = "notify-send corner"};

    auto& plugins = c.features.get<PluginsConfig>();
    plugins.sources = {
        {.kind = PluginSourceKind::Git,
         .name = "official",
         .location = "https://github.com/noctalia-dev/official-plugins"},
    };
    plugins.enabled = {"noctalia/notes"};
    plugins.autoUpdate = PluginAutoUpdateMode::Official;

    c.features.get<settings::PluginSettings>().byPlugin["noctalia/notes"]["folder"] = std::string("work");
    c.features.get<BarWidgets>().byName["probe_clock"] = {
        .type = "clock", .settings = {{"format", std::string("{:%H}")}}, .tables = {}
    };
    const auto placed = [](const char* id, DesktopSpot spot) {
      return GridWidgetState{
          .id = id, .type = "clock", .outputName = "DP-1", .settings = {}, .spot = std::move(spot)
      };
    };
    auto& desktop = c.features.get<DesktopWidgetsConfig>();
    desktop.enabled = false;
    desktop.widgets = {GridWidgetState{
        .id = "probe",
        .type = "clock",
        .outputName = "DP-1",
        .enabled = true,
        .settings = {},
        .spot = GridSpot{.size = {2, 1}, .place = {.column = 1, .row = 3}, .home = std::nullopt},
    }};
    auto& lockscreen = c.features.get<LockscreenWidgetsConfig>();
    lockscreen.enabled = true;
    lockscreen.widgets = {
        placed("free", FreeSpot{.x = 0.25F, .y = 0.75F, .width = 180.0F, .height = 120.0F}),
        placed("old", OldPlace{.cx = 40.0F, .cy = 60.0F}),
    };

    c.features.get<SystemConfig>().background = {.warn = false, .memoryMb = 350, .minUptimeMinutes = 45};

    c.features.get<BarSettings>().bars = {makeProbeBar()};
    return c;
  }

  void checkClamps() {
    // Calendar reminder lead is capped at a day ahead.
    {
      auto t = toml::parse("default_lead_minutes = 99999");
      CalendarConfig::Reminders r{};
      Diagnostics d;
      readInto(t, r, calendarRemindersSchema(), "calendar.reminders", d);
      if (r.defaultLeadMinutes != 1440) {
        fail("calendar.reminders.default_lead_minutes clamp: expected 1440");
      }
    }
    // sound_volume above the max clamps to 1.0.
    {
      auto t = toml::parse("sound_volume = 2.5");
      AudioConfig a{};
      Diagnostics d;
      readInto(t, a, audioSettingsSchema(), "audio", d);
      if (a.soundVolume != 1.0F) {
        fail("audio.sound_volume clamp: expected 1.0");
      }
    }
    // An empty lockscreen effect pool is the explicit way to disable animation.
    {
      auto t = toml::parse("transition = []");
      LockscreenConfig lockscreen{};
      Diagnostics d;
      readInto(t, lockscreen, lockscreenSettingsSchema(), "lockscreen", d);
      if (!lockscreen.transitions.empty()) {
        fail("lockscreen.transition: empty pool did not disable transitions");
      }
    }
    // Invalid transition values are surfaced instead of silently changing the
    // configured effect pool.
    {
      auto t = toml::parse(R"(transition = ["fade", "Fade", "unknown", 3])");
      LockscreenConfig lockscreen{};
      Diagnostics d;
      readInto(t, lockscreen, lockscreenSettingsSchema(), "lockscreen", d);
      if (lockscreen.transitions != std::vector{LockscreenTransition::Fade}) {
        fail("lockscreen.transition: valid values were not retained");
      }
      const auto warnings = std::ranges::count_if(d.entries, [](const Diagnostics::Entry& entry) {
        return entry.severity == Diagnostics::Severity::Warning && entry.path.starts_with("lockscreen.transition[");
      });
      if (warnings != 3) {
        fail("lockscreen.transition: invalid or incorrectly-cased entries were not reported");
      }
    }
    // Grace period is strictly opt-in: a config that never mentions the key keeps
    // requiring authentication, and an explicit 0 stays disabled.
    {
      auto t = toml::parse("lock_before_suspend = true");
      LockscreenConfig lockscreen{};
      Diagnostics d;
      readInto(t, lockscreen, lockscreenSettingsSchema(), "lockscreen", d);
      if (lockscreen.gracePeriodSeconds != 0) {
        fail("lockscreen.grace_period_seconds: missing key must default to 0 (passwordless unlock is opt-in)");
      }
      auto explicitZero = toml::parse("grace_period_seconds = 0");
      LockscreenConfig zero{};
      Diagnostics dZero;
      readInto(explicitZero, zero, lockscreenSettingsSchema(), "lockscreen", dZero);
      if (zero.gracePeriodSeconds != 0) {
        fail("lockscreen.grace_period_seconds: explicit 0 must stay disabled");
      }
    }
    // Clipboard history count accepts large text-heavy histories but still has
    // an explicit config ceiling.
    {
      auto t = toml::parse("clipboard_history_max_entries = 25000");
      ShellConfig s{};
      Diagnostics d;
      readInto(t, s, shellSchema(), "shell", d);
      if (s.features.get<ClipboardSettings>().historyMaxEntries != 10000) {
        fail("shell.clipboard_history_max_entries clamp: expected 10000");
      }
    }
  }

  void checkRetiredKeysLoadSilently() {
    {
      const toml::table t = toml::parse(R"(
circular_avatar = false
show_avatar_border = false
show_session_button = false
show_shortcut_labels = false
quick_tiles = ["wifi"]

[media]
show_visualizer = false

[[shortcuts]]
type = "wifi"
)");
      ControlCenterConfig c;
      Diagnostics d;
      readInto(t, c, controlCenterSettingsSchema(), "control_center", d);
      if (!d.entries.empty()) {
        fail("control_center: retired keys produced diagnostics");
      }
      if (c.quickTiles != std::vector<std::string>{"wifi"}) {
        fail("control_center: live key next to retired keys was not read");
      }
    }
    {
      const toml::table t = toml::parse(R"(
search_position = "top"
show_settings_button = false
width = 700
)");
      LauncherSettings l;
      Diagnostics d;
      readInto(t, l, launcherSettingsSchema(), "shell.launcher", d);
      if (!d.entries.empty() || l.width != 700) {
        fail("shell.launcher: retired keys produced diagnostics or hid a live key");
      }
    }
  }

  void checkMonitorOverrideChangeSet() {
    Config before;
    BarConfig bar;
    bar.name = "default";
    BarMonitorOverride monitor;
    monitor.match = "DP-1";
    bar.monitorOverrides.push_back(monitor);
    before.features.get<BarSettings>().bars.push_back(bar);

    Config scaleChanged = before;
    scaleChanged.features.get<BarSettings>().bars.front().monitorOverrides.front().scale = 1.5F;
    if (!computeConfigChangeSet(before, scaleChanged).changed<BarSettings>()) {
      fail("monitor scale override did not mark bars changed");
    }

    Config blurChanged = before;
    blurChanged.features.get<BarSettings>().bars.front().monitorOverrides.front().compositorBlur = false;
    if (!computeConfigChangeSet(before, blurChanged).changed<BarSettings>()) {
      fail("monitor compositor_blur override did not mark bars changed");
    }
  }

  std::pair<PluginsConfig, Diagnostics> parsePlugins(std::string_view config) {
    PluginsConfig plugins;
    Diagnostics diagnostics;
    const toml::table root = toml::parse(config);
    readInto(root, plugins, pluginsSchema(), "plugins", diagnostics);
    return {std::move(plugins), std::move(diagnostics)};
  }

  void checkPluginAutoUpdateMode() {
    const auto erroredOnAutoUpdate = [](const Diagnostics& diag) {
      return std::ranges::any_of(diag.entries, [](const auto& entry) {
        return entry.severity == Diagnostics::Severity::Error && entry.path == "plugins.auto_update";
      });
    };

    // Cases: config snippet, expected mode
    const auto cases = {
        std::pair{"auto_update = \"all\"", PluginAutoUpdateMode::All},
        std::pair{"auto_update = \"official\"", PluginAutoUpdateMode::Official},
        std::pair{"auto_update = \"none\"", PluginAutoUpdateMode::None},
    };
    for (const auto& [text, expected] : cases) {
      const auto [plugins, diag] = parsePlugins(text);
      if (plugins.autoUpdate != expected || diag.hasErrors()) {
        fail(
            std::string("plugins.auto_update: '")
            + text
            + "' should parse to "
            + std::string(enumToKey(kPluginAutoUpdateModes, expected))
        );
      }
    }
    // Unknown strings, unsupported types, and the legacy boolean form error
    // and leave the default in place.
    for (const auto text :
         {"auto_update = \"sometimes\"", "auto_update = 1.5", "auto_update = true", "auto_update = false"}) {
      const auto [plugins, diag] = parsePlugins(text);
      if (plugins.autoUpdate != PluginAutoUpdateMode::None || !erroredOnAutoUpdate(diag)) {
        fail(std::string("plugins.auto_update: '") + text + "' should error and keep the default");
      }
    }
  }

  void checkAutoUpdateScopeSelection() {
    // The official scope covers only a source Andromeda ships, and it ships none: a source the user added does not
    // enter it by its name.
    const std::vector<PluginSourceConfig> sources = {
        {.kind = PluginSourceKind::Git,
         .name = "official",
         .location = "https://github.com/noctalia-dev/official-plugins"},
        {.kind = PluginSourceKind::Git,
         .name = "community",
         .location = "https://github.com/noctalia-dev/community-plugins"},
        {.kind = PluginSourceKind::Git,
         .name = "disabled",
         .location = "https://example.invalid/disabled",
         .enabled = false},
        {.kind = PluginSourceKind::Path, .name = "local", .location = "/tmp/plugins"},
    };
    const auto expectLocations = [](std::string_view fixtureName, const std::vector<PluginSourceConfig>& fixture,
                                    PluginAutoUpdateMode mode, std::vector<std::string_view> locations) {
      std::vector<std::string_view> selected;
      for (const auto& source : fixture) {
        if (sourceInAutoUpdateScope(source, mode)) {
          selected.push_back(source.location);
        }
      }
      if (!std::ranges::equal(selected, locations)) {
        fail(
            "auto-update scope ("
            + std::string(fixtureName)
            + "): unexpected sources selected for "
            + std::string(enumToKey(kPluginAutoUpdateModes, mode))
        );
      }
    };
    expectLocations("defaults", sources, PluginAutoUpdateMode::None, {});
    expectLocations("defaults", sources, PluginAutoUpdateMode::Official, {});
    // Every enabled git source; disabled and path sources stay out.
    expectLocations(
        "defaults", sources, PluginAutoUpdateMode::All,
        {"https://github.com/noctalia-dev/official-plugins", "https://github.com/noctalia-dev/community-plugins"}
    );
    // A single source reusing the "official" name with an untrusted location is
    // legal config (names must be unique, locations need not), but the location
    // check must keep it out of the official scope.
    const std::vector<PluginSourceConfig> untrustedOfficial = {
        {.kind = PluginSourceKind::Git, .name = "official", .location = "https://example.invalid/untrusted"},
        {.kind = PluginSourceKind::Git,
         .name = "community",
         .location = "https://github.com/noctalia-dev/community-plugins"},
    };
    expectLocations("untrustedOfficial", untrustedOfficial, PluginAutoUpdateMode::Official, {});
    expectLocations(
        "untrustedOfficial", untrustedOfficial, PluginAutoUpdateMode::All,
        {"https://example.invalid/untrusted", "https://github.com/noctalia-dev/community-plugins"}
    );
  }

  void checkDuplicatePluginSourceRejection() {
    const auto erroredOnSource = [](const Diagnostics& diag) {
      return std::ranges::any_of(diag.entries, [](const auto& entry) {
        return entry.severity == Diagnostics::Severity::Error && entry.path == "plugins.source";
      });
    };
    // Legit official source first: the duplicate is dropped, the legit entry kept.
    const auto [legitPlugins, legitDiag] = parsePlugins(R"(
[[source]]
name = "official"
kind = "git"
location = "https://github.com/noctalia-dev/official-plugins"

[[source]]
name = "official"
kind = "git"
location = "https://example.invalid/untrusted"
)");
    if (!erroredOnSource(legitDiag)
        || legitPlugins.sources.size() != 1
        || legitPlugins.sources[0].location != "https://github.com/noctalia-dev/official-plugins") {
      fail("plugins.source: duplicate names must error and keep the first entry");
    }
  }

  void checkCalendarCredentialSourceValidation() {
    const auto parse = [](std::string_view accountConfig) {
      const toml::table table = toml::parse(accountConfig);
      CalendarConfig calendar;
      Diagnostics diagnostics;
      readInto(table, calendar, calendarSettingsSchema(), "calendar", diagnostics);
      return diagnostics;
    };

    const Diagnostics valid = parse(R"(
[account.agenix]
type = "caldav"
provider = "custom"
server_url = "https://dav.example.com/"
username = "user"
credential_source = "file"
password_file = "/run/agenix/noctalia-caldav"
)");
    if (valid.hasErrors()) {
      fail("calendar: valid file credential source was rejected");
    }

    const Diagnostics missingFile = parse(R"(
[account.agenix]
type = "caldav"
provider = "icloud"
username = "user"
credential_source = "file"
)");
    if (!missingFile.hasErrors()) {
      fail("calendar: file credential source accepted a missing password_file");
    }

    const Diagnostics conflictingFile = parse(R"(
[account.keyring]
type = "caldav"
provider = "icloud"
username = "user"
credential_source = "secret-service"
password_file = "/run/agenix/noctalia-caldav"
)");
    if (!conflictingFile.hasErrors()) {
      fail("calendar: secret-service credential source accepted password_file");
    }

    const Diagnostics unknownSource = parse(R"(
[account.invalid]
type = "caldav"
provider = "icloud"
username = "user"
credential_source = "automatic"
)");
    if (!unknownSource.hasErrors()) {
      fail("calendar: unknown credential source was not an error");
    }
  }

  void checkStorageKeySourceValidation() {
    const auto parse = [](std::string_view storageConfig) {
      const toml::table table = toml::parse(storageConfig);
      StorageConfig storage;
      Diagnostics diagnostics;
      readInto(table, storage, storageSettingsSchema(), "storage", diagnostics);
      return diagnostics;
    };

    const Diagnostics valid = parse(R"(
key_source = "file"
key_file = "/run/agenix/noctalia-storage-key"
)");
    if (valid.hasErrors()) {
      fail("storage: valid file key source was rejected");
    }

    const Diagnostics missingFile = parse(R"(
key_source = "file"
)");
    if (!missingFile.hasErrors()) {
      fail("storage: file key source accepted a missing key_file");
    }

    const Diagnostics conflictingFile = parse(R"(
key_source = "secret-service"
key_file = "/run/agenix/noctalia-storage-key"
)");
    if (!conflictingFile.hasErrors()) {
      fail("storage: secret-service key source accepted key_file");
    }

    const Diagnostics relativeFile = parse(R"(
key_source = "file"
key_file = "noctalia-storage-key"
)");
    if (!relativeFile.hasErrors()) {
      fail("storage: file key source accepted a relative key_file");
    }

    const Diagnostics unknownSource = parse(R"(
key_source = "automatic"
)");
    if (!unknownSource.hasErrors()) {
      fail("storage: unknown key source was not an error");
    }
    if (!isKnownConfigPath({"storage", "key_source"})
        || !isKnownConfigPath({"storage", "key_file"})
        || isKnownConfigPath({"shell", "clipboard_storage", "key_source"})) {
      fail("storage: canonical config paths were not enforced");
    }
  }

} // namespace

TEST_MAIN(config_schema_roundtrip) {
  checkIdleActionResolution();
  // Captured from the pre-refactor config_export::serialize for the fully-specified probe
  // bar. Pins byte-identical bar serialization across the schema migration: the
  // resolve-and-flatten monitor write and the conditional/optional fields must
  // emit exactly these bytes.
  const char* const kBarGolden =
      R"(order = [ "default" ]

[default]
border_width = 2.0
capsule_radius = 12.0
capsule_thickness = 0.5
center = [ "clock", "weather" ]
compositor_blur = false
enabled = false
end = [ "battery" ]
hide = "always"
islands = true
margin_edge = 5
margin_ends = 100
padding = 12
padding_end = -1
position = "bottom"
radius_bottom_left = 8
radius_bottom_right = 10
radius_top_left = 4
radius_top_right = 6
scale = 2.0
shadow = false
show_tooltip = false
start = [ "launcher" ]
thickness = 44
widget_spacing = 8

    [default.actions]
    middle = "none"
    right = "media toggle"

    [default.monitor.DP-1]
    border_width = 3.0
    capsule_radius = 30.0
    capsule_thickness = 0.25
    center = [ "media" ]
    compositor_blur = true
    enabled = true
    end = [ "volume" ]
    hide = "never"
    islands = true
    margin_edge = 9
    margin_ends = 70
    match = "DP-1"
    padding = 11
    padding_end = -1
    position = "top"
    radius_bottom_left = 3
    radius_bottom_right = 4
    radius_top_left = 1
    radius_top_right = 2
    scale = 1.5
    shadow = true
    show_tooltip = true
    start = [ "tray" ]
    thickness = 50
    widget_spacing = 7

        [default.monitor.DP-1.actions]
        middle = "none"
        right = "media toggle"

        [[default.monitor.DP-1.capsule_group]]
        accordion = false
        accordion_direction = "end"
        border = "#0F0E0D"
        border_width = 1.5
        enabled = true
        fill = "#F1F2F3"
        foreground = "#0C0B0A"
        hover_as_one = false
        id = "ogrp"
        members = [ "volume" ]
        opacity = 0.60000002384185791
        padding = 18.0
        radius = 9.0

    [[default.capsule_group]]
    accordion = true
    accordion_direction = "start"
    border = "#333435"
    border_width = 3.0
    enabled = true
    fill = "#222324"
    foreground = "#444546"
    hover_as_one = false
    id = "grp1"
    members = [ "clock", "weather" ]
    opacity = 0.80000001192092896
    padding = 20.0
    radius = 14.0
    widget_spacing = 10)";

  const Config probe = makeProbe();
  const toml::table serialized = config_export::serialize(probe);

  {
    Config pluginMapProbe;
    pluginMapProbe.features.get<settings::PluginSettings>().byPlugin["me/display-output"]["output_glyphs"] =
        WidgetSettingStringMap{{"eDP-1", "laptop"}, {"DP-1", "monitor"}};
    const toml::table pluginMapSerialized = config_export::serialize(pluginMapProbe);
    const auto* outputGlyphs = pluginMapSerialized["plugin_settings"]["me/display-output"]["output_glyphs"].as_table();
    if (outputGlyphs == nullptr
        || (*outputGlyphs)["eDP-1"].value<std::string>() != std::optional<std::string>{"laptop"}
        || (*outputGlyphs)["DP-1"].value<std::string>() != std::optional<std::string>{"monitor"}) {
      fail("plugin string-map setting did not serialize as a TOML table");
    }
  }

  // Bar: write parity against the captured golden, plus read-inverse via the
  // schemas (reconstructing the bar exactly as config_service does).
  {
    // The golden goes through the same toml++ printer, whose float digits differ between releases.
    const std::string golden = formatToml(toml::parse(kBarGolden));
    const std::string fresh = formatToml(*serialized["bar"].as_table());
    if (fresh != golden) {
      fail(
          "bar: serialization drifted from golden\n--- golden ---\n"
          + golden
          + "\n--- fresh ---\n"
          + fresh
      );
    }
  }
  {
    const auto* barTbl = serialized["bar"]["default"].as_table();
    BarConfig rt;
    rt.name = "default";
    Diagnostics diag;
    if (auto v = (*barTbl)["position"].value<std::string>()) {
      rt.position = *v;
    }
    readInto(*barTbl, rt, barFieldsSchema(), "bar.default", diag);
    if (const auto* monMap = (*barTbl)["monitor"].as_table()) {
      for (const auto& [monName, monNode] : *monMap) {
        if (const auto* monTbl = monNode.as_table()) {
          BarMonitorOverride ovr;
          ovr.match = std::string(monName.str());
          readInto(*monTbl, ovr, barMonitorOverrideSchema(), "bar.default.monitor", diag);
          rt.monitorOverrides.push_back(std::move(ovr));
        }
      }
    }
    if (!(rt == bars(probe)[0])) {
      fail("bar: read inverse did not reconstruct the original bar (incl. monitor override)");
    }
  }

  // Every schema-backed section must round-trip, AND the probe must actually populate
  // it. Iterating the section registry rather than a hand-written list means a new
  // section is covered the moment it is declared, and fails here until its probe
  // values are filled in.
  {
    const Config defaults;
    for (const SectionSpec& spec : sections()) {
      const std::string name(spec.name);
      if (spec.sectionEqual(probe, defaults)) {
        fail(name + ": makeProbe leaves this section at its defaults; populate it, or the round-trip is vacuous");
        continue;
      }
      const auto* sectionTbl = serialized[spec.name].as_table();
      if (sectionTbl == nullptr) {
        fail(name + ": config_export::serialize emitted no [" + name + "] table");
        continue;
      }
      Config roundtrip;
      Diagnostics diag;
      spec.read(*sectionTbl, roundtrip, diag);
      if (!spec.sectionEqual(roundtrip, probe)) {
        fail(name + ": read inverse did not reconstruct the original section");
      }
    }
  }

  // Section names must be unique across the registry and the custom root keys, or a
  // lookup would silently resolve to the wrong handler.
  {
    std::set<std::string_view> seen;
    for (const SectionSpec& spec : sections()) {
      if (!seen.insert(spec.name).second) {
        fail(std::string(spec.name) + ": duplicate section name in the registry");
      }
    }
    for (const std::string_view key : customRootKeys()) {
      if (!seen.insert(key).second) {
        fail(std::string(key) + ": custom root key collides with a registry section");
      }
    }
  }

  checkRootFeatureSection();
  checkPluginIdValidation();
  checkPluginSourceNameValidation();
  checkCalendarCredentialSourceValidation();
  checkStorageKeySourceValidation();
  checkClamps();
  checkRetiredKeysLoadSilently();
  checkMonitorOverrideChangeSet();
  checkPluginAutoUpdateMode();
  checkAutoUpdateScopeSelection();
  checkDuplicatePluginSourceRejection();

  if (g_failures == 0) {
    std::println("config_schema_roundtrip: all checks passed");
    return 0;
  }
  std::println(stderr, "config_schema_roundtrip: {} failure(s)", g_failures);
  return 1;
}
