#include "shell/settings/settings_registry_internal.h"
#include "config/app_icon_settings.h"
#include "widgets/placed_widgets.h"

#include "capture/screenshot_settings_schema.h"
#include "clipboard/clipboard_settings.h"
#include "config/config_types.h"
#include "config/schema/config_schema.h"
#include "config/schema/ranges.h"
#include "config/theme_settings.h"
#include "core/files/directory_scanner.h"
#include "core/log.h"
#include "core/process/process.h"
#include "i18n/i18n.h"
#include "launcher/panel_catalog.h"
#include "lockscreen/lockscreen_settings_schema.h"
#include "pipewire/sound_player.h"
#include "bar/widget_gesture.h"
#include "shell/bar/widget_gesture_defaults.h"
#include "shell/shortcuts/shortcut_registry.h"
#include "shell/color_spec_picker.h"
#include "shell/settings/duration_choices.h"
#include "shell/switcher/window_switcher_settings_schema.h"
#include "wallpaper/wallpaper_paths.h"
#include "wallpaper/wallpaper_settings.h"
#include "system/sysmon_threshold_profile.h"
#include "theme/builtin_palettes.h"
#include "ui/app_icon_colorization.h"
#include "util/file_utils.h"
#include "util/string_utils.h"
#include "compositors/settings_control.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

namespace settings {
  using namespace registry_detail;

  void registry_detail::add_security_settings(RegistryContext& ctx) {
    using i18n::tr;
    const auto& cfg = ctx.cfg;
    const auto& env = ctx.env;
    auto& entries = ctx.entries;
    auto& shellRows = ctx.shellRows;

    // Security
    for (const auto* key : {"offline_mode", "password_style"}) {
      appendRow(entries, shellRows, key);
    }
    const SettingVisibility lockscreenOn = [](const Config& c) { return lockscreenSettings(c).enabled; };
    const LockscreenConfig& lockscreen = lockscreenSettings(cfg);
    auto lockscreenRows = generateSchemaEntries(lockscreenSettingsSchema(), lockscreen, {"lockscreen"}, &env);
    appendRow(entries, lockscreenRows, "enabled");
    const auto lockRow = [&](std::string_view key, const SettingVisibility& visibleWhen) {
      appendRow(entries, lockscreenRows, key);
      entries.back().visibleWhen = visibleWhen;
    };
    for (const auto* key : {"lock_before_suspend", "lock_after_screen_off", "dnd", "grace_period_seconds"}) {
      lockRow(key, lockscreenOn);
    }
    static constexpr std::array<double, 5> kGraceSeconds{0, 5, 15, 30, 60};
    entries.back().control = durationSelect(
        kGraceSeconds, lockscreen.gracePeriodSeconds, 1, tr("settings.options.duration.immediately")
    );
    for (const auto* key : {"fingerprint", "face"}) {
      lockRow(key, lockscreenOn);
    }
    lockRow("face_on_request", [](const Config& c) {
      return lockscreenSettings(c).enabled && lockscreenSettings(c).face;
    });
    lockRow("theme", lockscreenOn);
    {
      // Andromeda-only rows: Ryoku draws its own dial and ignores layout and clock options.
      const SettingVisibility andromedaOn = [](const Config& c) {
        return lockscreenSettings(c).enabled && lockscreenSettings(c).theme == "andromeda";
      };
      lockRow("layout", andromedaOn);
      for (const auto* key : {"clock_style", "notification_content", "owner_message"}) {
        lockRow(key, andromedaOn);
      }
      lockRow("eye", [](const Config& c) {
        const LockscreenConfig& lock = lockscreenSettings(c);
        return lock.enabled && lock.theme == "andromeda" && !lock.logo;
      });
      lockRow("logo", andromedaOn);
      lockRow("logo_on_login", andromedaOn);
      lockRow("greeting", andromedaOn);
      const SettingVisibility greetingOn = [](const Config& c) {
        const LockscreenConfig& lock = lockscreenSettings(c);
        return lock.enabled && lock.theme == "andromeda" && lock.greeting;
      };
      for (const auto* key :
           {"greeting_text", "greeting_font", "greeting_animation", "greeting_after", "greeting_on_startup",
            "greeting_on_wake", "greeting_on_lock"}) {
        lockRow(key, greetingOn);
      }
    }
    lockRow("allow_empty_password", lockscreenOn);
    if (env.screencopySupported) {
      MultiSelectSetting transitions;
      transitions.options.reserve(std::size(kLockscreenTransitions));
      for (const auto& opt : kLockscreenTransitions) {
        transitions.options.push_back(SelectOption{std::string(opt.key), tr(opt.labelKey)});
      }
      transitions.selectedValues.reserve(lockscreen.transitions.size());
      for (const auto& transition : lockscreen.transitions) {
        transitions.selectedValues.emplace_back(enumToKey(kLockscreenTransitions, transition));
      }
      auto transitionEffects = makeEntry(
          SettingsSection::Security, "lock-screen", tr("settings.schema.lockscreen.transitions.label"),
          tr("settings.schema.lockscreen.transitions.description"), {"lockscreen", "transition"},
          std::move(transitions), "lock screen effects animation pool"
      );
      transitionEffects.visibleWhen = lockscreenOn;
      entries.push_back(std::move(transitionEffects));
    }
    {
      const SettingVisibility lockscreenWallpaperOn = [](const Config& c) {
        return lockscreenSettings(c).enabled;
      };
      auto e = makeEntry(
          SettingsSection::Security, "lock-screen", tr("settings.schema.lockscreen.wallpaper.label"),
          tr("settings.schema.lockscreen.wallpaper.description"), {"lockscreen", "wallpaper"},
          TextSetting{
              .value = lockscreen.wallpaper,
              .placeholder = tr("settings.schema.lockscreen.wallpaper.placeholder"),
              .browseMode = TextSettingBrowseMode::OpenFile,
              .browseFileExtensions = DirectoryScanner::imageExtensionFilter(true),
              .browseFallbackDirectory = wallpaper::resolveGlobalWallpaperDirectory(
                  wallpaperSettings(cfg),
                  wallpaper::effectiveThemeMode(
                      shellThemeMode(themeSettings(cfg)), shellThemeMode(themeSettings(cfg)) == ThemeMode::Light
                  )
              ),
          },
          "lock screen background image custom"
      );
      e.visibleWhen = lockscreenWallpaperOn;
      entries.push_back(std::move(e));
      auto folder = makeEntry(
          SettingsSection::Security, "lock-screen", tr("settings.schema.lockscreen.wallpaper-folder.label"),
          tr("settings.schema.lockscreen.wallpaper-folder.description"), {"lockscreen", "wallpaper_directory"},
          TextSetting{
              .value = lockscreen.wallpaperDirectory,
              .placeholder = tr("settings.schema.lockscreen.wallpaper-folder.placeholder"),
              .browseMode = TextSettingBrowseMode::SelectFolder,
          },
          "lock screen background folder pictures directory"
      );
      folder.visibleWhen = lockscreenWallpaperOn;
      entries.push_back(std::move(folder));
    }
    {
      const LockSaverConfig& saver = lockscreen.screensaver;
      const SettingVisibility saverOn = [](const Config& c) {
        const LockscreenConfig& lock = lockscreenSettings(c);
        return lock.enabled && lock.screensaver.play != LockSaverConfig::Play::Never;
      };
      auto saverRows = generateSchemaEntries(lockSaverRowsSchema(), saver, {"lockscreen", "screensaver"}, &env);
      appendRow(entries, saverRows, "play");
      entries.back().visibleWhen = lockscreenOn;
      appendRow(entries, saverRows, "minutes");
      entries.back().visibleWhen = saverOn;
      static constexpr std::array<double, 7> kSaverMinutes{1, 2, 5, 10, 15, 30, 60};
      entries.back().control = durationSelect(kSaverMinutes, saver.minutes, 60, {});
      auto picture = makeEntry(
          SettingsSection::Security, "screensaver", tr("settings.schema.lockscreen.screensaver-picture.label"),
          tr("settings.schema.lockscreen.screensaver-picture.description"), {"lockscreen", "screensaver", "picture"},
          TextSetting{
              .value = saver.picture,
              .placeholder = tr("settings.schema.lockscreen.screensaver-picture.placeholder"),
              .browseMode = TextSettingBrowseMode::OpenFile,
              .browseFileExtensions = DirectoryScanner::imageExtensionFilter(true),
          },
          "lock screen saver screensaver image wallpaper live"
      );
      picture.visibleWhen = saverOn;
      entries.push_back(std::move(picture));
      appendRow(entries, saverRows, "clock");
      entries.back().visibleWhen = saverOn;
    }
    lockRow("blur_intensity", lockscreenOn);
    lockRow("tint_intensity", lockscreenOn);
    {
      auto widgetRows = generateSchemaEntries(
          widgets::lockscreenWidgetsSchema(), cfg.features.get<LockscreenWidgetsConfig>(), {"lockscreen_widgets"}
      );
      appendRow(entries, widgetRows, "enabled");
      entries.back().visibleWhen = lockscreenOn;
    }
  }

  void registry_detail::add_shell_settings(RegistryContext& ctx) {
    using i18n::tr;
    const auto& cfg = ctx.cfg;
    const auto& env = ctx.env;
    auto& entries = ctx.entries;
    auto& shellRows = ctx.shellRows;

    // Shell
    entries.push_back(makeEntry(
        SettingsSection::Shell, "general", tr("settings.schema.shell.avatar-path.label"),
        tr("settings.schema.shell.avatar-path.description"), {"shell", "avatar_path"},
        TextSetting{
            .value = env.shellAvatarPath,
            .placeholder = tr("settings.schema.shell.avatar-path.placeholder"),
            .browseMode = TextSettingBrowseMode::OpenFile,
            .browseFileExtensions = DirectoryScanner::imageExtensionFilter(true)
        },
        "image picture"
    ));
    for (const auto* key : {"settings_window_translucent", "time_format", "date_format"}) {
      appendRow(entries, shellRows, key);
    }
    appendRow(entries, shellRows, "automount_drives");
    const SettingVisibility clipboardOn = [](const Config& c) { return clipboardSettings(c).enabled; };
    appendRow(entries, shellRows, "clipboard_enabled");
    for (const auto* key : {"clipboard_history_max_entries", "clipboard_auto_paste", "clipboard_image_action_command"}) {
      appendRow(entries, shellRows, key);
      entries.back().visibleWhen = clipboardOn;
    }
    auto screenshotRows =
        generateSchemaEntries(screenshotSettingsSchema(), screenshotSettings(cfg), {"shell", "screenshot"});
    for (const auto* key : {"timer", "remember_last_region", "show_cursor"}) {
      appendRow(entries, screenshotRows, key);
    }
    appendGroup(entries, screenshotRows, "screenshot-capture");
    appendGroup(entries, screenshotRows, "screenshot-annotation");
    for (const auto* key : {"copy_to_clipboard", "save_to_file", "directory", "filename_pattern", "format"}) {
      appendRow(entries, screenshotRows, key);
    }
    appendRow(entries, screenshotRows, "pipe_to_command");
    appendRow(entries, screenshotRows, "pipe_command");
    entries.back().visibleWhen = [](const Config& c) { return screenshotSettings(c).pipeToCommand; };
    auto windowSwitcherRows = generateSchemaEntries(
        windowSwitcherSettingsSchema(), windowSwitcherSettings(cfg), {"shell", "window_switcher"}
    );
    appendGroup(entries, windowSwitcherRows, "window-switcher");

    if (env.andromedaOverviewCloseOnLaunchSupported) {
      appendRow(entries, shellRows, "andromeda_overview_close_on_launch_enabled");
    }
  }

} // namespace settings
