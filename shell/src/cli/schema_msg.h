#pragma once

#include "cli/schema.h"

#include <array>
#include <string_view>

namespace noctalia::cli {

  inline constexpr std::array kMsgPluginsEnablePositionals{
      Positional{"author/plugin", {}, {}, true, false, false, "plugins_disabled"},
  };
  inline constexpr std::array kMsgPluginsDisablePositionals{
      Positional{"author/plugin", {}, {}, true, false, false, "plugins_enabled"},
  };
  inline constexpr std::array kMsgPluginsUpdatePositionals{
      Positional{"source-name", {}, {}, true, false, false},
  };
  inline constexpr std::array<std::string_view, 2> kMsgPluginSourceKindChoices{"git", "path"};
  inline constexpr std::array kMsgPluginsSourceAddPositionals{
      Positional{"name", {}, {}, true, false, false},
      Positional{"kind", {}, kMsgPluginSourceKindChoices, true, false, false},
      Positional{"location", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgPluginsSourceRemovePositionals{
      Positional{"name", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgPluginsSourceSubcommands{
      Command{"list", "List plugin sources", {}, {}, {}, {}, {}, false},
      Command{"add", "Add a plugin source", {}, {}, {}, kMsgPluginsSourceAddPositionals, {}, false},
      Command{"remove", "Remove a plugin source", {}, {}, {}, kMsgPluginsSourceRemovePositionals, {}, false},
  };
  inline constexpr std::array kMsgPluginsSubcommands{
      Command{"list", "List installed plugins", {}, {}, {}, {}, {}, false},
      Command{"enable", "Enable a plugin", {}, {}, {}, kMsgPluginsEnablePositionals, {}, false},
      Command{"disable", "Disable a plugin", {}, {}, {}, kMsgPluginsDisablePositionals, {}, false},
      Command{"update", "Update a plugin source", {}, {}, {}, kMsgPluginsUpdatePositionals, {}, false},
      Command{"source", "Manage plugin sources", {}, {}, {}, {}, kMsgPluginsSourceSubcommands, false},
  };

  inline constexpr std::array<std::string_view, 3> kMsgBarHideSetModeChoices{"never", "covered", "always"};
  inline constexpr std::array<std::string_view, 3> kMsgBarLayerSetLayerChoices{"top", "overlay", "auto"};
  inline constexpr std::array<std::string_view, 2> kMsgEffectsProfileSetKindChoices{"output", "input"};
  inline constexpr std::array<std::string_view, 4> kMsgDesktopLayoutSetPresetChoices{
      "andromeda", "macos", "windows", "tiling"
  };
  inline constexpr std::array<std::string_view, 4> kMsgLogLevelSetLevelChoices{"debug", "info", "warn", "error"};
  inline constexpr std::array<std::string_view, 11> kMsgMediaActionChoices{
      "next",        "previous",        "toggle",    "play",        "pause",     "stop",
      "next-player", "previous-player", "volume-up", "volume-down", "volume-set"
  };
  inline constexpr std::array<std::string_view, 6> kMsgNotificationDndSetStateChoices{"on",    "off", "true",
                                                                                      "false", "1",   "0"};
  inline constexpr std::array<std::string_view, 2> kMsgPowerCycleDirectionChoices{"next", "prev"};
  inline constexpr std::array<std::string_view, 8> kMsgSessionActionChoices{
      "lock", "lock-down", "suspend", "lock-and-suspend", "logout", "reboot", "reboot-uefi", "shutdown"
  };
  inline constexpr std::array<std::string_view, 5> kMsgDefaultAppChoices{
      "terminal", "files", "browser", "mail", "editor"
  };
  inline constexpr std::array<std::string_view, 2> kMsgTaskbarCycleDirectionChoices{"next", "prev"};
  inline constexpr std::array<std::string_view, 3> kMsgThemeModeSetModeChoices{"dark", "light", "auto"};
  inline constexpr std::array<std::string_view, 2> kMsgWorkspaceSwitchDirectionChoices{"next", "prev"};

  inline constexpr std::array kMsgAnnotatePositionals{
      Positional{"path", "Image file to open instead of the screen", {}, false, false, true},
  };
  inline constexpr std::array kMsgBarHideSetPositionals{
      Positional{"mode", {}, kMsgBarHideSetModeChoices, true, false, false},
      Positional{"bar-name", {}, {}, false, false, false},
      Positional{"monitor-selector", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgBarHidePositionals{
      Positional{"bar-name", {}, {}, false, false, false},
      Positional{"monitor-selector", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgBarLayerSetPositionals{
      Positional{"layer", {}, kMsgBarLayerSetLayerChoices, true, false, false},
      Positional{"bar-name", {}, {}, false, false, false},
      Positional{"monitor-selector", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgBarShowPositionals{
      Positional{"bar-name", {}, {}, false, false, false},
      Positional{"monitor-selector", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgBarTogglePositionals{
      Positional{"bar-name", {}, {}, false, false, false},
      Positional{"monitor-selector", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgBrightnessDownPositionals{
      Positional{"target", {}, {}, false, false, false},
      Positional{"step", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgBrightnessOsdPositionals{
      Positional{"value", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgBrightnessSetPositionals{
      Positional{"target", {}, {}, false, false, false},
      Positional{"value", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgBrightnessUpPositionals{
      Positional{"target", {}, {}, false, false, false},
      Positional{"step", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgCalendarEventPositionals{
      Positional{"json", {}, {}, true, false, true},
  };
  inline constexpr std::array kMsgCalendarEventsPositionals{
      Positional{"from", {}, {}, false, false, false},
      Positional{"to", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgClipboardCopyPositionals{
      Positional{"text", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgConfigGetPositionals{
      Positional{"path", "Dotted config path (e.g. theme.shell_mode)", {}, true, false, false},
  };
  inline constexpr std::array kMsgConfigSetPositionals{
      Positional{"path", "Dotted config path (e.g. theme.shell_mode)", {}, true, false, false},
      Positional{"value", "TOML value; quote strings (e.g. \"'light'\")", {}, true, false, false},
  };
  inline constexpr std::array kMsgConfigUnsetPositionals{
      Positional{"path", "Dotted config path (e.g. desktop_icons.snap_to_grid)", {}, true, false, false},
  };
  inline constexpr std::array kMsgDesktopLayoutSetPositionals{
      Positional{"preset", {}, kMsgDesktopLayoutSetPresetChoices, true, false, false},
  };
  inline constexpr std::array kMsgEffectsProfileSetPositionals{
      Positional{"kind", {}, kMsgEffectsProfileSetKindChoices, true, false, false},
      Positional{"profile", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgKeyboardBacklightOsdPositionals{
      Positional{"value", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgKeyboardBacklightSetPositionals{
      Positional{"value", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgLogLevelSetPositionals{
      Positional{"level", {}, kMsgLogLevelSetLevelChoices, true, false, false},
  };
  inline constexpr std::array kMsgMediaPositionals{
      Positional{"action", {}, kMsgMediaActionChoices, true, false, false},
      Positional{"step", "Volume step for volume-up and volume-down, or value for volume-set", {}, false, false, false},
  };
  inline constexpr std::array kMsgMicVolumeDownPositionals{
      Positional{"step", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgMicVolumeOsdPositionals{
      Positional{"value", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgMicVolumeSetPositionals{
      Positional{"value", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgMicVolumeUpPositionals{
      Positional{"step", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgNotificationDndSetPositionals{
      Positional{"state", {}, kMsgNotificationDndSetStateChoices, true, false, false},
  };
  inline constexpr std::array kMsgFocusStartPositionals{
      Positional{"focus", "dnd, work, personal, sleep or gaming", {}, true, false, false},
      Positional{"minutes", "ends after this many minutes; omitted: until ended", {}, false, false, false},
  };
  inline constexpr std::array kMsgTimerStartPositionals{
      Positional{"time", "minutes, or a time such as 90s, 1h20 or 1:30", {}, true, false, false},
      Positional{"name", {}, {}, false, false, true},
  };
  inline constexpr std::array kMsgTimerPositionals{
      Positional{"id", "as timer-status prints it", {}, true, false, false},
  };
  inline constexpr std::array kMsgAlarmSetPositionals{
      Positional{"time", "such as 6:30, 18:15 or 7am", {}, true, false, false},
      Positional{"days", "such as mon-fri, sat,sun or daily; without days it rings once", {}, false, false, false},
      Positional{"name", {}, {}, false, false, true},
  };
  inline constexpr std::array kMsgAlarmPositionals{
      Positional{"id", "as alarm-status prints it", {}, true, false, false},
  };
  inline constexpr std::array kMsgNotificationShowPositionals{
      Positional{"summary", {}, {}, true, false, false},
      Positional{"body", {}, {}, true, false, true},
  };
  inline constexpr std::array kMsgLiveActivityActionPositionals{
      Positional{"button", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgNotificationActionLatestPositionals{
      Positional{"action", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgNotificationReplyLatestPositionals{
      Positional{"text", {}, {}, true, false, true},
  };
  inline constexpr std::array kMsgOsdShowPositionals{
      Positional{"icon", {}, {}, true, false, false},
      Positional{
          "value",
          "Text shown next to the icon; NN% or a decimal 0.0 to 1.0 also draws the level bar",
          {},
          false,
          false,
          true
      },
  };
  inline constexpr std::array kMsgToastShowPositionals{
      Positional{"text", "Notice text next to a check glyph", {}, true, false, true},
  };
  inline constexpr std::array kMsgPanelClosePositionals{
      Positional{"id", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgPanelOpenPositionals{
      Positional{"id", {}, {}, true, false, false},
      Positional{"context", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgScreenRecordRegionPositionals{
      Positional{"geometry", "X,Y WxH in global logical pixels", {}, false, false, true},
  };
  inline constexpr std::array kMsgNotificationInvokeLatestPositionals{
      Positional{"action", {}, {}, false, false, false},
  };
  inline constexpr std::array<std::string_view, 3> kQuickShareVisibleChoices{"on", "off", "toggle"};
  inline constexpr std::array kMsgQuickShareVisiblePositionals{
      Positional{"state", {}, kQuickShareVisibleChoices, false, false, false},
  };
  inline constexpr std::array<std::string_view, 2> kQuickShareNearbyChoices{"on", "off"};
  inline constexpr std::array kMsgQuickShareNearbyPositionals{
      Positional{"state", {}, kQuickShareNearbyChoices, false, false, false},
  };
  inline constexpr std::array kMsgQuickShareSendPositionals{
      Positional{"id", {}, {}, true, false, false},
      Positional{"paths", {}, {}, true, true, false},
  };
  inline constexpr std::array kMsgLinkUnpairPositionals{
      Positional{"device-id", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgLinkSendFilePositionals{
      Positional{"device-id", {}, {}, true, false, false},
      Positional{"path", {}, {}, true, true, false},
  };
  inline constexpr std::array<std::string_view, 1> kMsgLinkRingModeChoices{"stop"};
  inline constexpr std::array kMsgLinkRingPositionals{
      Positional{"device-id", {}, {}, true, false, false},
      Positional{"mode", {}, kMsgLinkRingModeChoices, false, false, false},
  };
  inline constexpr std::array<std::string_view, 2> kMsgLinkShareKindChoices{"text", "link"};
  inline constexpr std::array kMsgLinkSharePositionals{
      Positional{"device-id", {}, {}, true, false, false},
      Positional{"kind", {}, kMsgLinkShareKindChoices, true, false, false},
      Positional{"text", {}, {}, true, false, true},
  };
  inline constexpr std::array kMsgPanelTogglePositionals{
      Positional{"id", {}, {}, true, false, false},
      Positional{"context", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgPluginPositionals{
      Positional{"author/plugin:entry", {}, {}, true, false, false, "plugin_prefix"},
      Positional{"target[:bar-name]", {}, {}, true, false, false},
      Positional{"event", {}, {}, true, false, false},
      Positional{"payload", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgPowerCyclePositionals{
      Positional{"direction", {}, kMsgPowerCycleDirectionChoices, false, false, false},
  };
  inline constexpr std::array kMsgPowerSetPositionals{
      Positional{"profile", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgScreenshotFullscreenPositionals{
      Positional{
          "target",
          "pick, all, or a monitor connector or description; the focused monitor when omitted",
          {},
          false,
          false,
          true
      },
  };
  inline constexpr std::array kMsgSessionPositionals{
      Positional{"action", {}, kMsgSessionActionChoices, true, false, false},
  };
  inline constexpr std::array kMsgSettingsOpenPositionals{
      Positional{"context", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgDefaultAppOpenPositionals{
      Positional{"category", {}, kMsgDefaultAppChoices, true, false, false},
  };
  inline constexpr std::array kMsgAppLaunchPositionals{
      Positional{"desktop-id", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgLauncherRunPositionals{
      Positional{"provider", {}, {}, true, false, false},
      Positional{"id", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgActivityOpenPositionals{
      Positional{"row", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgSettingsOpenPluginPositionals{
      Positional{"plugin-id", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgSettingsOpenWidgetPositionals{
      Positional{"bar-name", {}, {}, false, false, false},
      Positional{"widget-name", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgSettingsTogglePositionals{
      Positional{"context", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgTaskbarCyclePositionals{
      Positional{"direction", {}, kMsgTaskbarCycleDirectionChoices, true, false, false},
  };
  inline constexpr std::array kMsgThemeModeSetPositionals{
      Positional{"mode", {}, kMsgThemeModeSetModeChoices, true, false, false},
  };
  inline constexpr std::array kMsgVolumeDownPositionals{
      Positional{"step", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgVolumeOsdPositionals{
      Positional{"value", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgVolumeSetPositionals{
      Positional{"value", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgVolumeUpPositionals{
      Positional{"step", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgWallpaperGetPositionals{
      Positional{"connector", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgWallpaperNextPositionals{
      Positional{"connector", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgWallpaperPreviousPositionals{
      Positional{"connector", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgWallpaperRandomPositionals{
      Positional{"connector", {}, {}, false, false, false},
  };
  inline constexpr std::array kMsgWallpaperSetPositionals{
      Positional{"connector", {}, {}, false, false, false},
      Positional{"path", {}, {}, true, false, false},
  };
  inline constexpr std::array<std::string_view, 8> kMsgWindowSwitcherActionChoices{"close",     "hide",      "hold",
                                                                                   "open-next", "open-prev", "next",
                                                                                   "prev",      "commit"};
  inline constexpr std::array<std::string_view, 4> kMsgWindowSwitcherScopeChoices{
      "all", "output", "workspace", "current"
  };
  inline constexpr std::array kMsgWindowSwitcherPositionals{
      Positional{"action", {}, kMsgWindowSwitcherActionChoices, false, false, false},
      Positional{"scope", {}, kMsgWindowSwitcherScopeChoices, false, false, false},
  };
  inline constexpr std::array kMsgWorkspaceAlertAddPositionals{
      Positional{"workspace", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgWorkspaceAlertAddWindowPositionals{
      Positional{"window-id", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgWorkspaceAlertClearPositionals{
      Positional{"workspace", {}, {}, true, false, false},
  };
  inline constexpr std::array kMsgWorkspaceSwitchPositionals{
      Positional{"direction", {}, kMsgWorkspaceSwitchDirectionChoices, true, false, false},
  };
  inline constexpr std::array<std::string_view, 4> kMsgScreenshotFormatChoices{"png", "jpeg", "webp", "jxl"};
  inline constexpr std::array kMsgScreenshotFlags{
      Flag{"--save-to-file", {}, {}, "Set save_to_file = true for this call", {}, {}, false, false},
      Flag{"--no-save-to-file", {}, {}, "Set save_to_file = false for this call", {}, {}, false, false},
      Flag{"--copy-to-clipboard", {}, {}, "Set copy_to_clipboard = true for this call", {}, {}, false, false},
      Flag{"--no-copy-to-clipboard", {}, {}, "Set copy_to_clipboard = false for this call", {}, {}, false, false},
      Flag{"--pipe-to-command", {}, {}, "Set pipe_to_command = true for this call", {}, {}, false, false},
      Flag{"--no-pipe-to-command", {}, {}, "Set pipe_to_command = false for this call", {}, {}, false, false},
      Flag{"--freeze-screen", {}, {}, "Does nothing: the screen always holds still", {}, {}, false, false},
      Flag{"--no-freeze-screen", {}, {}, "Does nothing: the screen always holds still", {}, {}, false, false},
      Flag{"--confirm-region", {}, {}, "Set confirm_region = true for this call", {}, {}, false, false},
      Flag{"--no-confirm-region", {}, {}, "Set confirm_region = false for this call", {}, {}, false, false},
      Flag{"--remember-last-region", {}, {}, "Set remember_last_region = true for this call", {}, {}, false, false},
      Flag{"--no-remember-last-region", {}, {}, "Set remember_last_region = false for this call", {}, {}, false, false},
      Flag{"--show-cursor", {}, {}, "Set show_cursor = true for this call", {}, {}, false, false},
      Flag{"--no-show-cursor", {}, {}, "Set show_cursor = false for this call", {}, {}, false, false},
      Flag{"--annotate", {}, {}, "Set annotate = true for this call", {}, {}, false, false},
      Flag{"--no-annotate", {}, {}, "Set annotate = false for this call", {}, {}, false, false},
      Flag{
          "--skip-annotate-on-copy-save",
          {},
          {},
          "Set skip_annotate_on_copy_save = true for this call",
          {},
          {},
          false,
          false
      },
      Flag{
          "--no-skip-annotate-on-copy-save",
          {},
          {},
          "Set skip_annotate_on_copy_save = false for this call",
          {},
          {},
          false,
          false
      },
      // From before the mark-up window: key bindings that still name them keep working.
      Flag{"--close-on-copy", {}, {}, "No longer does anything", {}, {}, false, false},
      Flag{"--no-close-on-copy", {}, {}, "No longer does anything", {}, {}, false, false},
      Flag{"--close-on-save", {}, {}, "No longer does anything", {}, {}, false, false},
      Flag{"--no-close-on-save", {}, {}, "No longer does anything", {}, {}, false, false},
      Flag{"--copy-on-close", {}, {}, "No longer does anything", {}, {}, false, false},
      Flag{"--no-copy-on-close", {}, {}, "No longer does anything", {}, {}, false, false},
      Flag{"--append-mode-suffix", {}, {}, "Set append_mode_suffix = true for this call", {}, {}, false, false},
      Flag{"--no-append-mode-suffix", {}, {}, "Set append_mode_suffix = false for this call", {}, {}, false, false},
      Flag{"--pipe-command", {}, "<command>", "Set pipe_command for this call", {}, {}, false, false},
      Flag{
          "--directory",
          {},
          "<dir>",
          "Set directory for this call; relative paths resolve against the caller's directory",
          {},
          {},
          false,
          false
      },
      Flag{"--filename-pattern", {}, "<pattern>", "Set filename_pattern for this call", {}, {}, false, false},
      Flag{"--format", {}, "<format>", "Set format for this call", kMsgScreenshotFormatChoices, {}, false, false},
      Flag{"--quality", {}, "<1-100>", "Set quality for this call", {}, {}, false, false},
  };

  namespace msg {
    inline constexpr Command activityCheck{
        "activity-check", "Run the background-activity check now and post any new warnings", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command activityOpen{
        "activity-open",
        "Open the Activity window, optionally with a row (app ID or unit name) selected",
        {},
        {},
        {},
        kMsgActivityOpenPositionals,
        {},
        false
    };
    inline constexpr Command appLaunch{
        "app-launch", "Launch an app by desktop ID, as the launcher does (a running app opens a window)",
        {},           {},
        {},           kMsgAppLaunchPositionals,
        {},           false
    };
    inline constexpr Command launcherRun{"launcher-run",
                                         "Run a launcher result by provider and id, as its key does",
                                         {},
                                         {},
                                         {},
                                         kMsgLauncherRunPositionals,
                                         {},
                                         false};
    inline constexpr Command defaultAppOpen{
        "default-app-open",
        "Open the default app for a category, as set in Settings > Default Apps",
        {},
        {},
        {},
        kMsgDefaultAppOpenPositionals,
        {},
        false
    };
    inline constexpr Command activityDump{
        "activity-dump", "Print Activity rows as JSON and keep sampling for 10 s", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command annotate{
        "annotate",
        "Open an image file in the mark-up window, or the screen as it is now",
        {},
        {},
        kMsgScreenshotFlags,
        kMsgAnnotatePositionals,
        {},
        false
    };
    inline constexpr Command barHideSet{
        "bar-hide-set", "Set when a system bar hides", {}, {}, {}, kMsgBarHideSetPositionals, {}, false
    };
    inline constexpr Command barHide{"bar-hide", "Hide one or all system bars and release their layout gaps",
                                     {},         {},
                                     {},         kMsgBarHidePositionals,
                                     {},         false};
    inline constexpr Command barLayerSet{
        "bar-layer-set", "Set one or all system bar layers", {}, {}, {}, kMsgBarLayerSetPositionals, {}, false
    };
    inline constexpr Command appMenu{"app-menu", "Open the focused window's app menu", {}, {}, {}, {}, {}, false};
    inline constexpr Command barShow{
        "bar-show", "Show one or all system bars", {}, {}, {}, kMsgBarShowPositionals, {}, false
    };
    inline constexpr Command barToggle{
        "bar-toggle", "Toggle visibility for one or all system bars", {}, {}, {}, kMsgBarTogglePositionals, {}, false
    };
    inline constexpr Command bluetoothDisable{"bluetooth-disable", "Disable Bluetooth", {}, {}, {}, {}, {}, false};
    inline constexpr Command bluetoothEnable{"bluetooth-enable", "Enable Bluetooth", {}, {}, {}, {}, {}, false};
    inline constexpr Command bluetoothStatus{"bluetooth-status", "Print Bluetooth state", {}, {}, {}, {}, {}, false};
    inline constexpr Command bluetoothToggle{"bluetooth-toggle", "Toggle Bluetooth", {}, {}, {}, {}, {}, false};
    inline constexpr Command brightnessDown{
        "brightness-down",
        "Decrease brightness (defaults to current monitor)",
        {},
        {},
        {},
        kMsgBrightnessDownPositionals,
        {},
        false
    };
    inline constexpr Command brightnessListBacklightDevices{
        "brightness-list-backlight-devices", "List available sysfs backlight device names", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command brightnessOsd{
        "brightness-osd",
        "Show brightness OSD without changing brightness",
        {},
        {},
        {},
        kMsgBrightnessOsdPositionals,
        {},
        false
    };
    inline constexpr Command brightnessSet{"brightness-set",
                                           "Set brightness (defaults to current monitor)",
                                           {},
                                           {},
                                           {},
                                           kMsgBrightnessSetPositionals,
                                           {},
                                           false};
    inline constexpr Command brightnessUp{
        "brightness-up",
        "Increase brightness (defaults to current monitor)",
        {},
        {},
        {},
        kMsgBrightnessUpPositionals,
        {},
        false
    };
    inline constexpr Command caffeineDisable{
        "caffeine-disable", "Disable caffeine (idle inhibitor)", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command caffeineEnable{
        "caffeine-enable", "Enable caffeine (idle inhibitor)", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command caffeineToggle{
        "caffeine-toggle", "Toggle caffeine (idle inhibitor)", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command calendarAdd{
        "calendar-add",
        "Add an event to a calendar on this computer",
        "title and start (2026-12-25 or 2026-12-25T13:00) are required. Optional: end (of an all-day event: the day "
        "after it), location, notes, time_zone, "
        "rule (an iCalendar RRULE, FREQ=WEEKLY), reminder_minutes ([10]) and folder (from calendar-list).",
        {},
        {},
        kMsgCalendarEventPositionals,
        {},
        false
    };
    inline constexpr Command calendarChange{
        "calendar-change",
        "Change an event in a calendar on this computer",
        "id, occurrence and scope (this, later or all) name the event as calendar-events prints it; the other fields "
        "are those of calendar-add.",
        {},
        {},
        kMsgCalendarEventPositionals,
        {},
        false
    };
    inline constexpr Command calendarEvents{
        "calendar-events",
        "Print the events from one day up to another as JSON (7 days from today)",
        {},
        {},
        {},
        kMsgCalendarEventsPositionals,
        {},
        false
    };
    inline constexpr Command calendarList{
        "calendar-list", "Print the calendars on this computer that take events as JSON", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command calendarRedo{
        "calendar-redo", "Make the last undone calendar change again", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command calendarRemove{
        "calendar-remove",
        "Remove an event from a calendar on this computer: id, occurrence, scope",
        {},
        {},
        {},
        kMsgCalendarEventPositionals,
        {},
        false
    };
    inline constexpr Command calendarUndo{
        "calendar-undo", "Take back the last calendar change", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command clipboardClear{"clipboard-clear", "Clear clipboard history", {}, {}, {}, {}, {}, false};
    inline constexpr Command clipboardCopy{
        "clipboard-copy", "Copy text to the clipboard", {}, {}, {}, kMsgClipboardCopyPositionals, {}, false
    };
    inline constexpr Command clipboardText{
        "clipboard-text",
        "Print the most recent clipboard text (empty when the selection holds no text)",
        {},
        {},
        {},
        {},
        {},
        false
    };
    inline constexpr Command configGet{"config-get", "Get a config value",     {}, {},
                                       {},           kMsgConfigGetPositionals, {}, false};
    inline constexpr Command configSet{"config-set", "Set a config value",     {}, {},
                                       {},           kMsgConfigSetPositionals, {}, false};
    inline constexpr Command configUnset{
        "config-unset",
        "Drop a value set by Settings or config-set: the config file or default applies again",
        {},
        {},
        {},
        kMsgConfigUnsetPositionals,
        {},
        false
    };
    inline constexpr Command configReload{"config-reload", "Reload the config file", {}, {}, {}, {}, {}, false};
    inline constexpr Command desktopWidgetsEdit{
        "desktop-widgets-edit", "Open the desktop widgets editor", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command desktopWidgetsExit{
        "desktop-widgets-exit", "Close the desktop widgets editor", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command desktopWidgetsHide{
        "desktop-widgets-hide",
        "Hide desktop widgets now (runtime only; does not change the saved setting)",
        {},
        {},
        {},
        {},
        {},
        false
    };
    inline constexpr Command desktopWidgetsShow{
        "desktop-widgets-show",
        "Show desktop widgets now (runtime only; does not change the saved setting)",
        {},
        {},
        {},
        {},
        {},
        false
    };
    inline constexpr Command desktopWidgetsToggle{
        "desktop-widgets-toggle",
        "Toggle desktop widgets visibility (runtime only; does not change the saved setting)",
        {},
        {},
        {},
        {},
        {},
        false
    };
    inline constexpr Command desktopWidgetsToggleEdit{
        "desktop-widgets-toggle-edit", "Toggle desktop widgets edit mode", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command dockHide{"dock-hide", "Hide the dock (persists override)", {}, {}, {}, {}, {}, false};
    inline constexpr Command dockReload{"dock-reload", "Reload dock configuration", {}, {}, {}, {}, {}, false};
    inline constexpr Command dockState{"dock-state", "Print each dock's smart auto-hide inputs", {}, {}, {}, {}, {},
                                       false};
    inline constexpr Command dockShow{"dock-show", "Show the dock (persists override)", {}, {}, {}, {}, {}, false};
    inline constexpr Command dockToggle{"dock-toggle", "Toggle dock visibility (persists override)", {}, {}, {}, {}, {},
                                        false};
    inline constexpr Command dpmsOff{"dpms-off", "Turn monitors off", {}, {}, {}, {}, {}, false};
    inline constexpr Command dpmsOn{"dpms-on", "Turn monitors on", {}, {}, {}, {}, {}, false};
    inline constexpr Command desktopLayoutSet{
        "desktop-layout-set",
        "Apply a Desktop Layout preset, as the Settings gallery does",
        {},
        {},
        {},
        kMsgDesktopLayoutSetPositionals,
        {},
        false
    };
    inline constexpr Command effectsProfileSet{
        "effects-profile-set",
        "Set the EasyEffects output or input profile",
        {},
        {},
        {},
        kMsgEffectsProfileSetPositionals,
        {},
        false
    };
    // The reply waits for staging (wallpaper copies), which a loaded disk slows.
    inline constexpr Command greeterSync{
        "greeter-sync",          "Sync wallpaper, colors, and monitor layout to the greeter", {}, {}, {}, {}, {}, false,
        std::chrono::seconds(60)
    };
    inline constexpr Command keyboardBacklightDown{
        "keyboard-backlight-down", "Decrease all keyboard backlights by one level", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command keyboardBacklightOsd{
        "keyboard-backlight-osd",
        "Show keyboard backlight OSD without changing brightness",
        {},
        {},
        {},
        kMsgKeyboardBacklightOsdPositionals,
        {},
        false
    };
    inline constexpr Command keyboardBacklightSet{
        "keyboard-backlight-set",
        "Set all keyboard backlights (0-100 percentage)",
        {},
        {},
        {},
        kMsgKeyboardBacklightSetPositionals,
        {},
        false
    };
    inline constexpr Command keyboardBacklightToggle{
        "keyboard-backlight-toggle", "Toggle all keyboard backlights on/off", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command keyboardBacklightUp{
        "keyboard-backlight-up", "Increase all keyboard backlights by one level", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command keyboardLayoutCycle{
        "keyboard-layout-cycle", "Switch to the next keyboard layout", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command lockscreenWidgetsEdit{
        "lockscreen-widgets-edit", "Open the lockscreen widgets editor", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command lockscreenWidgetsExit{
        "lockscreen-widgets-exit", "Close the lockscreen widgets editor", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command lockscreenWidgetsToggleEdit{
        "lockscreen-widgets-toggle-edit", "Toggle lockscreen widgets edit mode", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command logLevelSet{
        "log-level-set", "Set the console log level", {}, {}, {}, kMsgLogLevelSetPositionals, {}, false
    };
    inline constexpr Command logLevelStatus{
        "log-level-status", "Print the current console log level", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command debugCaches{
        "debug-caches",
        "List the caches: name, entries, bytes, entry limit, byte limit; largest first",
        {},
        {},
        {},
        {},
        {},
        false
    };
    inline constexpr Command debugOwners{
        "debug-owners",
        "List what each part of the shell cost since it started: wake-ups, frames, surface and cache memory",
        {},
        {},
        {},
        {},
        {},
        false
    };
    inline constexpr Command debugThreads{
        "debug-threads", "List the threads the shell created (dsk- prefix)", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command media{"media", "Control active media playback", {}, {}, {}, kMsgMediaPositionals, {},
                                   false};
    inline constexpr Command micMute{"mic-mute", "Toggle microphone mute", {}, {}, {}, {}, {}, false};
    inline constexpr Command micVolumeDown{
        "mic-volume-down", "Decrease microphone volume", {}, {}, {}, kMsgMicVolumeDownPositionals, {}, false
    };
    inline constexpr Command micVolumeOsd{
        "mic-volume-osd",
        "Show the microphone volume OSD without changing volume (defaults to the current volume)",
        {},
        {},
        {},
        kMsgMicVolumeOsdPositionals,
        {},
        false
    };
    inline constexpr Command micVolumeSet{
        "mic-volume-set", "Set microphone volume", {}, {}, {}, kMsgMicVolumeSetPositionals, {}, false
    };
    inline constexpr Command micVolumeUp{
        "mic-volume-up", "Increase microphone volume", {}, {}, {}, kMsgMicVolumeUpPositionals, {}, false
    };
    inline constexpr Command networkToggle{"network-toggle",
                                           "Disconnect the active network, or reconnect when nothing is connected",
                                           {},
                                           {},
                                           {},
                                           {},
                                           {},
                                           false};
    inline constexpr Command nightlightDisable{
        "nightlight-disable", "Disable night light schedule", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command nightlightEnable{
        "nightlight-enable", "Enable night light schedule", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command nightlightForceToggle{
        "nightlight-force-toggle", "Toggle forced night light mode", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command nightlightToggle{
        "nightlight-toggle", "Toggle night light schedule", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command notificationClearActive{
        "notification-clear-active", "Dismiss all currently active notifications", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command notificationClearHistory{
        "notification-clear-history", "Clear notification history", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command notificationDndSet{
        "notification-dnd-set",
        "Set notification Do Not Disturb state",
        {},
        {},
        {},
        kMsgNotificationDndSetPositionals,
        {},
        false
    };
    inline constexpr Command focusShell{
        "focus-shell",
        "Move the keyboard focus into the system bar and dock, or back to the window",
        {},
        {},
        {},
        {},
        {},
        false
    };
    inline constexpr Command focusStart{
        "focus-start", "Start a Focus", {}, {}, {}, kMsgFocusStartPositionals, {}, false
    };
    inline constexpr Command focusEnd{"focus-end", "End the Focus that is on", {}, {}, {}, {}, {}, false};
    inline constexpr Command focusStatus{
        "focus-status", "Print the Focus that is on as JSON: id, until, held", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command timerStart{
        "timer-start", "Start a timer and print its id", {}, {}, {}, kMsgTimerStartPositionals, {}, false
    };
    inline constexpr Command timerPause{
        "timer-pause", "Pause a timer, or let a paused one go on", {}, {}, {}, kMsgTimerPositionals, {}, false
    };
    inline constexpr Command timerAdd{"timer-add", "Add a minute to a timer", {}, {}, {}, kMsgTimerPositionals, {}, false};
    inline constexpr Command timerStop{
        "timer-stop", "End a timer, or answer one that rings", {}, {}, {}, kMsgTimerPositionals, {}, false
    };
    inline constexpr Command timerStatus{
        "timer-status", "Print the timers as JSON: id, name, state, total and left in seconds", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command alarmSet{
        "alarm-set", "Set an alarm and print its id", {}, {}, {}, kMsgAlarmSetPositionals, {}, false
    };
    inline constexpr Command alarmOn{"alarm-on", "Turn an alarm on", {}, {}, {}, kMsgAlarmPositionals, {}, false};
    inline constexpr Command alarmOff{"alarm-off", "Turn an alarm off", {}, {}, {}, kMsgAlarmPositionals, {}, false};
    inline constexpr Command alarmRemove{"alarm-remove", "Delete an alarm", {}, {}, {}, kMsgAlarmPositionals, {}, false};
    inline constexpr Command alarmStop{
        "alarm-stop", "Answer an alarm that rings, or end its snooze", {}, {}, {}, kMsgAlarmPositionals, {}, false
    };
    inline constexpr Command alarmSnooze{"alarm-snooze", "Snooze an alarm that rings", {}, {}, {}, kMsgAlarmPositionals, {}, false};
    inline constexpr Command alarmStatus{
        "alarm-status", "Print the alarms as JSON: their settings, state and next time", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command notificationDndStatus{
        "notification-dnd-status", "Print notification Do Not Disturb state", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command notificationDndToggle{
        "notification-dnd-toggle", "Toggle notification Do Not Disturb state", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command notificationInvokeLatest{
        "notification-invoke-latest",
        "Invoke the default action, or the given action key, of the most recent notification offering it",
        {},
        {},
        {},
        kMsgNotificationInvokeLatestPositionals,
        {},
        false
    };
    inline constexpr Command liveActivityStatus{
        "live-activity",
        "Print the center island live activity: title, subtitle and its buttons, or none",
        {},
        {},
        {},
        {},
        {},
        false
    };
    inline constexpr Command livePlacesStatus{
        "live-places", "Print the taskbar's live places, one per line: title, subtitle and its button, or -", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command dockAppsStatus{
        "dock-apps", "Print the apps of a dock in the panel, one per line: app, state, unread count and middle, then its \"+N\" and the Trash; or none", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command liveCardStatus{
        "live-card", "Print the rows of the open card of live things: title, subtitle, second button and button, or none", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command agentsWatch{
        "agents-watch", "Show the AI agents that the agent service has now; the service itself runs this", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command statsStatus{
        "stats", "Print the numbers in the system bar in their order, or none", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command statsCardStatus{
        "stats-card", "Print the rows of the open card of the computer's numbers: name, value and caption, or none", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command liveActivityAction{
        "live-activity-action",
        "Press a button of the center island live activity, from its end: primary, secondary or third",
        {},
        {},
        {},
        kMsgLiveActivityActionPositionals,
        {},
        false
    };
    inline constexpr Command notificationActionLatest{
        "notification-action-latest",
        "Invoke an action of the most recent notification that still offers it (a toast or a center entry)",
        {},
        {},
        {},
        kMsgNotificationActionLatestPositionals,
        {},
        false
    };
    inline constexpr Command notificationReplyLatest{
        "notification-reply-latest",
        "Send an inline reply through the most recent active notification that takes one",
        {},
        {},
        {},
        kMsgNotificationReplyLatestPositionals,
        {},
        false
    };
    inline constexpr Command notificationDismissLatest{
        "notification-dismiss-latest", "Dismiss the most recent active notification", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command notificationShow{"notification-show",
                                              "Show an internal Andromeda notification",
                                              {},
                                              {},
                                              {},
                                              kMsgNotificationShowPositionals,
                                              {},
                                              false};
    inline constexpr Command osdDisable{"osd-disable", "Disable OSD popups", {}, {}, {}, {}, {}, false};
    inline constexpr Command osdEnable{"osd-enable", "Enable OSD popups", {}, {}, {}, {}, {}, false};
    inline constexpr Command osdShow{"osd-show", "Show a custom OSD popup", {}, {},
                                     {},         kMsgOsdShowPositionals,    {}, false};
    inline constexpr Command osdToggle{"osd-toggle", "Toggle OSD popups", {}, {}, {}, {}, {}, false};
    inline constexpr Command osdUndo{"osd-undo", "Press Undo on the OSD that shows", {}, {}, {}, {}, {}, false};
    inline constexpr Command readAloud{"read-aloud", "Read the selected text aloud, or stop", {}, {}, {}, {}, {}, false};
    inline constexpr Command captionsToggle{
        "captions-toggle", "Turn live captions on or off", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command dictateToggle{
        "dictate-toggle", "Start or stop voice typing into the focused text field", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command copyText{
        "copy-text", "Copy the text of a part of the screen", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command toastShow{"toast-show", "Show a short notice above the bottom edge", {}, {},
                                       {},           kMsgToastShowPositionals,                    {}, false};
    inline constexpr Command panelClose{
        "panel-close",
        "Close the active panel, or close the named panel if it is active",
        {},
        {},
        {},
        kMsgPanelClosePositionals,
        {},
        false
    };
    inline constexpr Command panelOpen{
        "panel-open", "Open a panel by id, optionally with context (e.g. launcher /emo, control-center detail-sound)",
        {},           {},
        {},           kMsgPanelOpenPositionals,
        {},           false
    };
    inline constexpr Command panelState{
        "panel-state", "Print the open panel id and its page, or none", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command panelRect{
        "panel-rect", "Print the open panel card as x y width height and the island top, in output pixels, or none",
        {},           {},
        {},           {},
        {},           false
    };
    inline constexpr Command panelToggle{
        "panel-toggle",
        "Toggle a panel by id, optionally with context (e.g. launcher /emo, control-center detail-sound)",
        {},
        {},
        {},
        kMsgPanelTogglePositionals,
        {},
        false
    };
    inline constexpr Command plugin{
        "plugin", "Dispatch an event to a plugin entry", {}, {}, {}, kMsgPluginPositionals, {}, false
    };
    inline constexpr Command plugins{
        "plugins",
        "Manage plugins and sources (list/enable/disable/update, source list/add/remove)",
        {},
        {},
        {},
        {},
        kMsgPluginsSubcommands,
        false
    };
    inline constexpr Command powerCycle{
        "power-cycle",
        "Step through UPower's ordered profile list, forward by default (wraps)",
        {},
        {},
        {},
        kMsgPowerCyclePositionals,
        {},
        false
    };
    inline constexpr Command powerSet{
        "power-set", "Set the UPower power profile (e.g. performance, balanced, power-saver)",
        {},          {},
        {},          kMsgPowerSetPositionals,
        {},          false
    };
    inline constexpr Command screenshot{
        "screenshot",
        "Open the screenshot bar to take an area, a window or a screen",
        {},
        {},
        kMsgScreenshotFlags,
        {},
        {},
        false
    };
    inline constexpr Command screenshotAnnotate{
        "screenshot-annotate",
        "Take a picture of the screen and open it in the mark-up window",
        {},
        {},
        kMsgScreenshotFlags,
        {},
        {},
        false
    };
    inline constexpr Command screenshotFullscreen{
        "screenshot-fullscreen",
        "Capture the focused monitor by default, pick interactively with pick, or all outputs with all",
        {},
        {},
        kMsgScreenshotFlags,
        kMsgScreenshotFullscreenPositionals,
        {},
        false
    };
    inline constexpr Command screenshotRegion{
        "screenshot-region", "Start an interactive region screenshot", {}, {}, kMsgScreenshotFlags, {}, {}, false
    };
    inline constexpr Command screenshotWindow{
        "screenshot-window", "Capture the focused window", {}, {}, kMsgScreenshotFlags, {}, {}, false
    };
    inline constexpr Command session{"session", "Run a built-in session action", {}, {},
                                     {},        kMsgSessionPositionals,          {}, false};
    inline constexpr Command settingsClose{"settings-close", "Close the settings window", {}, {}, {}, {}, {}, false};
    inline constexpr Command configDiagnostics{
        "config-diagnostics", "Show the compositor's configuration problems (the compositor sends it)", {}, {}, {}, {},
        {}, true
    };
    inline constexpr Command plainStart{
        "plain-start",
        "Say that the compositor left the user's extras out: on or off (the compositor sends it)",
        {},
        {},
        {},
        {},
        {},
        true
    };
    inline constexpr Command reportSave{
        "report-save", "Save what just happened (logs, crashes, versions) in one text file and open it", {}, {}, {}, {},
        {}, false
    };
    inline constexpr Command gameTools{
        "game-tools",
        "Show or hide the tools of the game: around it while it is fullscreen, else in the card of the computer's numbers",
        {}, {}, {}, {}, {}, false
    };
    inline constexpr Command powerOverlay{
        "power-overlay", "Show or hide the full-screen power choices (Ctrl+Alt+Delete, power key)", {}, {}, {}, {}, {},
        false
    };
    inline constexpr Command settingsOpen{
        "settings-open",
        "Open Settings; an existing window moves only for a user click, not for this command; optionally open a "
        "section",
        {},
        {},
        {},
        kMsgSettingsOpenPositionals,
        {},
        false
    };
    inline constexpr Command settingsOpenPlugin{
        "settings-open-plugin",
        "Open the settings window at a plugin's settings (e.g. noctalia/notes)",
        {},
        {},
        {},
        kMsgSettingsOpenPluginPositionals,
        {},
        false
    };
    inline constexpr Command settingsOpenWidget{
        "settings-open-widget",
        "Open the settings window at a system bar widget; from a widget gesture, targets that widget",
        {},
        {},
        {},
        kMsgSettingsOpenWidgetPositionals,
        {},
        false
    };
    inline constexpr Command settingsToggle{
        "settings-toggle",
        "Close focused Settings if idle on this output; otherwise open it. With context, request a section instead",
        {},
        {},
        {},
        kMsgSettingsTogglePositionals,
        {},
        false
    };
    inline constexpr Command onScreenKeyboardToggle{
        "on-screen-keyboard-toggle", "Open or close the on-screen keyboard", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command overviewToggle{
        "overview-toggle", "Open or close the overview on the focused output", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command showDesktop{
        "show-desktop", "Minimize or restore every window on the focused workspace", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command status{"status", "Print current state as JSON", {}, {}, {}, {}, {}, false};
    inline constexpr std::array<std::string_view, 4> kSubscribeTopics{"bluetooth", "media", "network", "power-profile"};
    inline constexpr std::array kSubscribePositionals{
        Positional{"topic", "Event topics; none = all", kSubscribeTopics, false, true, false},
    };
    inline constexpr Command subscribe{
        "subscribe", "Print events as JSON lines until interrupted", {}, {}, {}, kSubscribePositionals, {}, false
    };
    inline constexpr Command taskbarCycle{
        "taskbar-cycle",
        "Step to the adjacent task or workspace group in the invoking taskbar",
        {},
        {},
        {},
        kMsgTaskbarCyclePositionals,
        {},
        false
    };
    inline constexpr Command themeModeGet{
        "theme-mode-get", "Print the current resolved theme mode", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command themeModeSet{"theme-mode-set",
                                          "Set theme mode and persist to overrides.toml",
                                          {},
                                          {},
                                          {},
                                          kMsgThemeModeSetPositionals,
                                          {},
                                          false};
    inline constexpr Command themeModeToggle{
        "theme-mode-toggle", "Toggle theme mode between dark and light", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command volumeDown{
        "volume-down", "Decrease speaker volume", {}, {}, {}, kMsgVolumeDownPositionals, {}, false
    };
    inline constexpr Command volumeMute{"volume-mute", "Toggle speaker mute", {}, {}, {}, {}, {}, false};
    inline constexpr Command volumeOsd{
        "volume-osd", "Show the volume OSD without changing volume (defaults to the current volume)",
        {},           {},
        {},           kMsgVolumeOsdPositionals,
        {},           false
    };
    inline constexpr Command volumeSet{"volume-set", "Set speaker volume",     {}, {},
                                       {},           kMsgVolumeSetPositionals, {}, false};
    inline constexpr Command volumeUp{"volume-up", "Increase speaker volume", {}, {},
                                      {},          kMsgVolumeUpPositionals,   {}, false};
    inline constexpr Command wallpaperGet{
        "wallpaper-get",
        "Print default wallpaper path, or effective path for an output",
        {},
        {},
        {},
        kMsgWallpaperGetPositionals,
        {},
        false
    };
    inline constexpr Command wallpaperNext{"wallpaper-next",
                                           "Switch to the next wallpaper immediately",
                                           {},
                                           {},
                                           {},
                                           kMsgWallpaperNextPositionals,
                                           {},
                                           false};
    inline constexpr Command wallpaperPrevious{
        "wallpaper-previous",
        "Switch to the previous wallpaper immediately",
        {},
        {},
        {},
        kMsgWallpaperPreviousPositionals,
        {},
        false
    };
    inline constexpr Command wallpaperRandom{"wallpaper-random",
                                             "Switch to a random wallpaper immediately",
                                             {},
                                             {},
                                             {},
                                             kMsgWallpaperRandomPositionals,
                                             {},
                                             false};
    inline constexpr Command wallpaperSet{
        "wallpaper-set",
        "Set wallpaper for all or a specific output (persisted)",
        {},
        {},
        {},
        kMsgWallpaperSetPositionals,
        {},
        false
    };
    inline constexpr Command wifiDisable{"wifi-disable", "Disable Wi-Fi", {}, {}, {}, {}, {}, false};
    inline constexpr Command wifiEnable{"wifi-enable", "Enable Wi-Fi", {}, {}, {}, {}, {}, false};
    inline constexpr Command wifiStatus{"wifi-status", "Print Wi-Fi state", {}, {}, {}, {}, {}, false};
    inline constexpr Command airplaneStatus{"airplane-status", "Print airplane mode state", {}, {}, {}, {}, {}, false};
    inline constexpr Command airplaneToggle{
        "airplane-toggle", "Toggle airplane mode (every radio)", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command globalShortcuts{
        "global-shortcuts", "List shortcuts apps bound through the GlobalShortcuts portal", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command screenRecordStatus{
        "screen-record-status", "Print whether a screen recording is running", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command screenRecordRegion{
        "screen-record-region",
        "Record a region picked on screen, or given as \"X,Y WxH\"; stops a recording",
        {},
        {},
        {},
        kMsgScreenRecordRegionPositionals,
        {},
        false
    };
    inline constexpr Command screenRecordToggle{
        "screen-record-toggle", "Start a screen recording to ~/Videos, or stop and save it", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command hotspotStatus{"hotspot-status", "Print Wi-Fi hotspot state", {}, {}, {}, {}, {}, false};
    inline constexpr Command hotspotToggle{"hotspot-toggle", "Toggle the Wi-Fi hotspot", {}, {}, {}, {}, {}, false};
    inline constexpr Command linkDevices{
        "link-devices", "Print paired phones: id, connected or disconnected, name", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command linkPair{
        "link-pair", "Open a phone pairing window; link-pairing reports its code", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command linkPairing{
        "link-pairing",
        "Print the pairing state: open <code> <uri>, paired <name>, failed <reason>, or none",
        {},
        {},
        {},
        {},
        {},
        false
    };
    inline constexpr Command quickShareVisible{
        "quickshare-visible",
        "Print or set whether nearby Android devices can find this desktop over Quick Share",
        {},
        {},
        {},
        kMsgQuickShareVisiblePositionals,
        {},
        false
    };
    inline constexpr Command quickShareNearby{
        "quickshare-nearby",
        "Print nearby Quick Share receivers (id and name), or start or stop looking with on or off; on looks for 2 "
        "minutes, so repeat it to keep looking",
        {},
        {},
        {},
        kMsgQuickShareNearbyPositionals,
        {},
        false
    };
    inline constexpr Command quickShareSend{
        "quickshare-send",
        "Send files to a nearby Quick Share receiver by its id from quickshare-nearby",
        {},
        {},
        {},
        kMsgQuickShareSendPositionals,
        {},
        false
    };
    inline constexpr Command locationStatus{"location-status",
                                            "Print the resolved location: latitude, longitude, source, and name",
                                            {},
                                            {},
                                            {},
                                            {},
                                            {},
                                            false};
    inline constexpr Command linkUnpair{
        "link-unpair", "Unpair a phone by id", {}, {}, {}, kMsgLinkUnpairPositionals, {}, false
    };
    inline constexpr Command linkSendFile{
        "link-send-file", "Send files to a connected phone", {}, {}, {}, kMsgLinkSendFilePositionals, {}, false
    };
    inline constexpr Command linkRing{"link-ring", "Ring a connected phone at full volume, or stop it",
                                      {},          {},
                                      {},          kMsgLinkRingPositionals,
                                      {},          false};
    inline constexpr Command linkRinging{
        "link-ringing",
        "Print what rings: desktop <device-id> for a phone ringing this desktop, phone <device-id>, or none",
        {},
        {},
        {},
        {},
        {},
        false
    };
    inline constexpr Command linkShare{
        "link-share", "Send text or a link to a connected phone", {}, {}, {}, kMsgLinkSharePositionals, {}, false
    };
    inline constexpr Command wifiToggle{"wifi-toggle", "Toggle Wi-Fi", {}, {}, {}, {}, {}, false};
    inline constexpr Command windowMenu{
        "window-menu", "Show a window's menu at a point of a display (the compositor sends it)", {}, {}, {}, {}, {}, true
    };
    inline constexpr Command windowSwitcher{"window-switcher",
                                            "Open, step, commit or close the window switcher overlay",
                                            {},
                                            {},
                                            {},
                                            kMsgWindowSwitcherPositionals,
                                            {},
                                            false};
    inline constexpr Command workspaceAlertAdd{
        "workspace-alert-add",
        "Add a workspace alert (by number, name, or id)",
        {},
        {},
        {},
        kMsgWorkspaceAlertAddPositionals,
        {},
        false
    };
    inline constexpr Command workspaceAlertAddWindow{
        "workspace-alert-add-window",
        "Add a workspace alert for a window",
        {},
        {},
        {},
        kMsgWorkspaceAlertAddWindowPositionals,
        {},
        false
    };
    inline constexpr Command workspaceAlertClear{
        "workspace-alert-clear", "Clear a workspace alert", {}, {}, {}, kMsgWorkspaceAlertClearPositionals, {}, false
    };
    inline constexpr Command workspaceAlertClearAll{
        "workspace-alert-clear-all", "Clear all workspace alerts", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command workspaceAlertStatus{
        "workspace-alert-status", "Print workspace alerts", {}, {}, {}, {}, {}, false
    };
    inline constexpr Command workspaceSwitch{
        "workspace-switch",
        "Switch to the adjacent workspace on the target monitor (stops at both ends)",
        {},
        {},
        {},
        kMsgWorkspaceSwitchPositionals,
        {},
        false
    };
  } // namespace msg

  inline constexpr std::array kMsgSubcommands{
      msg::activityCheck,
      msg::activityDump,
      msg::activityOpen,
      msg::airplaneStatus,
      msg::airplaneToggle,
      msg::annotate,
      msg::appLaunch,
      msg::launcherRun,
      msg::defaultAppOpen,
      msg::barHideSet,
      msg::barHide,
      msg::barLayerSet,
      msg::appMenu,
      msg::barShow,
      msg::barToggle,
      msg::bluetoothDisable,
      msg::bluetoothEnable,
      msg::bluetoothStatus,
      msg::bluetoothToggle,
      msg::brightnessDown,
      msg::brightnessListBacklightDevices,
      msg::brightnessOsd,
      msg::brightnessSet,
      msg::brightnessUp,
      msg::caffeineDisable,
      msg::caffeineEnable,
      msg::caffeineToggle,
      msg::calendarAdd,
      msg::calendarChange,
      msg::calendarEvents,
      msg::calendarList,
      msg::calendarRedo,
      msg::calendarRemove,
      msg::calendarUndo,
      msg::clipboardClear,
      msg::clipboardCopy,
      msg::clipboardText,
      msg::configGet,
      msg::configSet,
      msg::configUnset,
      msg::configReload,
      msg::desktopWidgetsEdit,
      msg::desktopWidgetsExit,
      msg::desktopWidgetsHide,
      msg::desktopWidgetsShow,
      msg::desktopWidgetsToggle,
      msg::desktopLayoutSet,
      msg::desktopWidgetsToggleEdit,
      msg::dockHide,
      msg::dockReload,
      msg::dockShow,
      msg::dockState,
      msg::dockToggle,
      msg::dpmsOff,
      msg::dpmsOn,
      msg::effectsProfileSet,
      msg::globalShortcuts,
      msg::greeterSync,
      msg::hotspotStatus,
      msg::hotspotToggle,
      msg::keyboardBacklightDown,
      msg::keyboardBacklightOsd,
      msg::keyboardBacklightSet,
      msg::keyboardBacklightToggle,
      msg::keyboardBacklightUp,
      msg::keyboardLayoutCycle,
      msg::linkDevices,
      msg::linkPair,
      msg::linkPairing,
      msg::linkSendFile,
      msg::linkRing,
      msg::linkRinging,
      msg::linkShare,
      msg::linkUnpair,
      msg::liveActivityAction,
      msg::liveActivityStatus,
      msg::livePlacesStatus,
      msg::dockAppsStatus,
      msg::liveCardStatus,
      msg::agentsWatch,
      msg::statsStatus,
      msg::statsCardStatus,
      msg::quickShareVisible,
      msg::locationStatus,
      msg::quickShareNearby,
      msg::quickShareSend,
      msg::lockscreenWidgetsEdit,
      msg::lockscreenWidgetsExit,
      msg::lockscreenWidgetsToggleEdit,
      msg::logLevelSet,
      msg::logLevelStatus,
      msg::debugCaches,
      msg::debugOwners,
      msg::debugThreads,
      msg::media,
      msg::micMute,
      msg::micVolumeDown,
      msg::micVolumeOsd,
      msg::micVolumeSet,
      msg::micVolumeUp,
      msg::networkToggle,
      msg::nightlightDisable,
      msg::nightlightEnable,
      msg::nightlightForceToggle,
      msg::nightlightToggle,
      msg::notificationClearActive,
      msg::notificationClearHistory,
      msg::notificationDndSet,
      msg::notificationDndStatus,
      msg::notificationDndToggle,
      msg::focusShell,
      msg::focusStart,
      msg::focusEnd,
      msg::focusStatus,
      msg::timerStart,
      msg::timerPause,
      msg::timerAdd,
      msg::timerStop,
      msg::timerStatus,
      msg::alarmSet,
      msg::alarmOn,
      msg::alarmOff,
      msg::alarmRemove,
      msg::alarmStop,
      msg::alarmSnooze,
      msg::alarmStatus,
      msg::notificationInvokeLatest,
      msg::notificationActionLatest,
      msg::notificationReplyLatest,
      msg::notificationDismissLatest,
      msg::notificationShow,
      msg::osdDisable,
      msg::osdEnable,
      msg::osdShow,
      msg::osdToggle,
      msg::osdUndo,
      msg::readAloud,
      msg::captionsToggle,
      msg::dictateToggle,
      msg::copyText,
      msg::toastShow,
      msg::panelClose,
      msg::panelOpen,
      msg::panelRect,
      msg::panelState,
      msg::panelToggle,
      msg::plugin,
      msg::plugins,
      msg::powerCycle,
      msg::powerSet,
      msg::screenRecordStatus,
      msg::screenRecordRegion,
      msg::screenRecordToggle,
      msg::screenshot,
      msg::screenshotAnnotate,
      msg::screenshotFullscreen,
      msg::screenshotRegion,
      msg::screenshotWindow,
      msg::session,
      msg::settingsClose,
      msg::gameTools,
      msg::powerOverlay,
      msg::configDiagnostics,
      msg::plainStart,
      msg::reportSave,
      msg::settingsOpen,
      msg::settingsOpenPlugin,
      msg::settingsOpenWidget,
      msg::settingsToggle,
      msg::onScreenKeyboardToggle,
      msg::overviewToggle,
      msg::showDesktop,
      msg::status,
      msg::subscribe,
      msg::taskbarCycle,
      msg::themeModeGet,
      msg::themeModeSet,
      msg::themeModeToggle,
      msg::volumeDown,
      msg::volumeMute,
      msg::volumeOsd,
      msg::volumeSet,
      msg::volumeUp,
      msg::wallpaperGet,
      msg::wallpaperNext,
      msg::wallpaperPrevious,
      msg::wallpaperRandom,
      msg::wallpaperSet,
      msg::wifiDisable,
      msg::wifiEnable,
      msg::wifiStatus,
      msg::wifiToggle,
      msg::windowMenu,
      msg::windowSwitcher,
      msg::workspaceAlertAdd,
      msg::workspaceAlertAddWindow,
      msg::workspaceAlertClear,
      msg::workspaceAlertClearAll,
      msg::workspaceAlertStatus,
      msg::workspaceSwitch,
  };

  inline constexpr std::array kMsgFlags{
      Flag{"--json", {}, {}, "Reply as JSON: {\"ok\", \"text\", \"data\"}", {}, {}, false, false},
  };

  inline constexpr Command kMsgCmd{
      "msg", "Send a command to the running instance", {}, {}, kMsgFlags, {}, kMsgSubcommands, false,
  };

  [[nodiscard]] constexpr const Command* findMsgCommand(std::string_view name) {
    for (const Command& command : kMsgCmd.subcommands) {
      if (command.name == name)
        return &command;
    }
    return nullptr;
  }

} // namespace noctalia::cli
