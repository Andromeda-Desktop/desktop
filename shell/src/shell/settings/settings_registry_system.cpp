#include "app_catalog/desktop_entry.h"
#include "notification/focus.h"
#include "shell/settings/settings_registry_internal.h"
#include "config/app_icon_settings.h"

#include "alerts/battery_settings_schema.h"
#include "config/config_types.h"
#include "control_center/control_center_settings_schema.h"
#include "dbus/bluetooth/bluetooth_settings_schema.h"
#include "pipewire/audio_settings_schema.h"
#include "config/schema/config_schema.h"
#include "config/schema/ranges.h"
#include "calendar/calendar_settings_schema.h"
#include "hooks/hook_settings.h"
#include "notes/notes_settings_schema.h"
#include "system/brightness_settings_schema.h"
#include "system/location_settings_schema.h"
#include "system/night_light_settings_schema.h"
#include "system/weather_settings_schema.h"
#include "core/files/directory_scanner.h"
#include "core/log.h"
#include "core/process/process.h"
#include "dbus/service_notice.h"
#include "dbus/system_interactive_call.h"
#include "i18n/i18n.h"
#include "idle/idle_settings_schema.h"
#include "launcher/panel_catalog.h"
#include "lockscreen/lockscreen_settings.h"
#include "notification/notification_settings_schema.h"
#include "pipewire/sound_player.h"
#include "session/session_settings.h"
#include "bar/widget_gesture.h"
#include "shell/bar/widget_gesture_defaults.h"
#include "shell/shortcuts/shortcut_registry.h"
#include "shell/color_spec_picker.h"
#include "shell/settings/duration_choices.h"
#include "shell/settings/idle_times.h"
#include "shell/settings/settings_choices.h"
#include "wallpaper/wallpaper_paths.h"
#include "theme/builtin_palettes.h"
#include "ui/app_icon_colorization.h"
#include "util/file_utils.h"
#include "util/string_utils.h"
#include "compositors/settings_control.h"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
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

  void registry_detail::add_system_settings(RegistryContext& ctx) {
    using i18n::tr;
    const auto& cfg = ctx.cfg;
    const auto& env = ctx.env;
    auto& entries = ctx.entries;
    auto& shellRows = ctx.shellRows;

    // System
    if (env.batteryAvailable) {
      if (env.systemBatteryAvailable) {
        auto batteryRows = generateSchemaEntries(batterySettingsSchema(), batterySettings(cfg), {"battery"});
        appendRow(entries, batteryRows, "warning_threshold");
        if (!env.powerProfiles.empty()) {
          for (const std::string_view key : {"profile_on_ac", "profile_on_battery"}) {
            appendRow(entries, batteryRows, key);
            std::erase_if(std::get<SelectSetting>(entries.back().control).options, [&env](const SelectOption& o) {
              return !o.value.empty() && !std::ranges::contains(env.powerProfiles, o.value);
            });
          }
        }
      }
      for (const auto& device : env.batteryDeviceOptions) {
        int value = 0;
        if (const auto it = env.batteryWarningThresholds.find(device.value); it != env.batteryWarningThresholds.end()) {
          value = it->second;
        }
        entries.push_back(makeEntry(
            SettingsSection::System, "battery",
            tr("settings.schema.system.battery-device-warning-threshold.label", "device", device.label),
            tr("settings.schema.system.battery-device-warning-threshold.description"),
            {"battery", "device", device.value, "warning_threshold"},
            SliderSetting{std::clamp(value, 0, 100), 0.0F, 100.0F, 1.0F, true},
            std::string("battery device low warning threshold notification ") + device.label + " " + device.value
        ));
      }
    }
    if (!env.schedExtScheduler.empty()) {
      entries.push_back(makeEntry(
          SettingsSection::System, "performance", tr("settings.schema.system.app-priority.label"),
          tr("settings.schema.system.app-priority.description", "scheduler", env.schedExtScheduler), {},
          ButtonSetting{
              .label = tr("settings.schema.system.app-priority.button"),
              .action = [] { (void)process::runAsync({"xdg-open", "https://docs.kernel.org/scheduler/sched-ext.html"}); },
          },
          "app priority cpu scheduler sched_ext scx boost performance"
      ));
    }
    if (env.openActivity) {
      const std::size_t count = env.backgroundActivityCount.value_or(0);
      entries.push_back(makeEntry(
          SettingsSection::System, "performance", tr("settings.schema.system.background-activity.label"),
          !env.backgroundActivityCount ? tr("settings.schema.system.background-activity.description-unchecked")
          : count == 0                 ? tr("settings.schema.system.background-activity.description-none")
          : count == 1 ? tr("settings.schema.system.background-activity.description-one")
                       : tr("settings.schema.system.background-activity.description", "count", std::to_string(count)),
          {}, ButtonSetting{.label = tr("settings.schema.system.background-activity.button"), .action = env.openActivity},
          "background activity services task manager processes memory cpu autostart login"
      ));
    }
    appendRow(entries, shellRows, "screen_time_enabled");

    // Location: single source of "where am I"; shared by weather, night light, and theme auto mode.
    auto locationRows = generateSchemaEntries(locationSettingsSchema(), locationSettings(cfg), {"location"});
    appendRow(entries, locationRows, "auto_locate");
    const SettingVisibility autoLocateOff = [](const Config& c) { return !locationSettings(c).autoLocate; };
    appendRow(entries, locationRows, "address");
    entries.back().visibleWhen = autoLocateOff;

    // Custom scheduling: explicit sunrise/sunset times for night light and theme auto mode.
    appendRow(entries, locationRows, "custom_schedule");
    // A schedule needs both times, so turning it on fills in a missing one.
    std::get<ToggleSetting>(entries.back().control).groupedCommit = [location = locationSettings(cfg)](bool on) {
      std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> writes{
          {{"location", "custom_schedule"}, on}
      };
      if (on && location.sunset.empty()) {
        writes.push_back({{"location", "sunset"}, std::string("18:30")});
      }
      if (on && location.sunrise.empty()) {
        writes.push_back({{"location", "sunrise"}, std::string("06:30")});
      }
      return writes;
    };
    const SettingVisibility customScheduleOn = [](const Config& c) { return locationSettings(c).customSchedule; };
    appendRow(entries, locationRows, "sunset");
    entries.back().visibleWhen = customScheduleOn;
    appendRow(entries, locationRows, "sunrise");
    entries.back().visibleWhen = customScheduleOn;

    // Weather: consumes the resolved location.
    auto weatherRows = generateSchemaEntries(weatherSettingsSchema(), weatherSettings(cfg), {"weather"});
    appendRow(entries, weatherRows, "enabled");
    const SettingVisibility weatherOn = [](const Config& c) { return weatherSettings(c).enabled; };
    appendRow(entries, weatherRows, "unit");
    entries.back().visibleWhen = weatherOn;

    const NightLightConfig& nightLight = nightLightSettings(cfg);
    auto nightLightRows = generateSchemaEntries(nightLightSettingsSchema(), nightLight, {"nightlight"}, &env);
    appendRow(entries, nightLightRows, "enabled");
    if (env.gammaControlAvailable) {
      appendRow(entries, nightLightRows, "adaptive");
      const SettingVisibility nightLightOn = [](const Config& c) { return nightLightSettings(c).enabled; };
      appendRow(entries, nightLightRows, "force");
      entries.back().visibleWhen = nightLightOn;
      // Both sliders span the same range; the day > night invariant is enforced at commit time
      // via SliderSetting::linkedCommit, which pushes the other temperature when needed.
      appendRow(entries, nightLightRows, "temperature_day");
      entries.back().visibleWhen = nightLightOn;
      std::get<SliderSetting>(entries.back().control).linkedCommit = [curNight =
                                                                          nightLight.nightTemperature](double v) {
        std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> overrides;
        const auto newDay = std::clamp(
            static_cast<std::int32_t>(std::lround(v)), NightLightConfig::kTemperatureMin,
            NightLightConfig::kTemperatureMax
        );
        if (newDay - NightLightConfig::kTemperatureGap < curNight) {
          std::int32_t pushedNight =
              std::max(NightLightConfig::kTemperatureMin, newDay - NightLightConfig::kTemperatureGap);
          if (pushedNight + NightLightConfig::kTemperatureGap > newDay) {
            // Day was below kTemperatureMin + kTemperatureGap; bump day up too. The slider value
            // refresh comes through the rebuilt registry on the next config reload.
            const std::int32_t bumpedDay =
                std::min(NightLightConfig::kTemperatureMax, pushedNight + NightLightConfig::kTemperatureGap);
            overrides.emplace_back(
                std::vector<std::string>{"nightlight", "temperature_day"}, static_cast<std::int64_t>(bumpedDay)
            );
          }
          overrides.emplace_back(
              std::vector<std::string>{"nightlight", "temperature_night"}, static_cast<std::int64_t>(pushedNight)
          );
        }
        return overrides;
      };

      appendRow(entries, nightLightRows, "temperature_night");
      entries.back().visibleWhen = nightLightOn;
      std::get<SliderSetting>(entries.back().control).linkedCommit = [curDay = nightLight.dayTemperature](double v) {
        std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> overrides;
        const auto newNight = std::clamp(
            static_cast<std::int32_t>(std::lround(v)), NightLightConfig::kTemperatureMin,
            NightLightConfig::kTemperatureMax
        );
        if (curDay - NightLightConfig::kTemperatureGap < newNight) {
          std::int32_t pushedDay =
              std::min(NightLightConfig::kTemperatureMax, newNight + NightLightConfig::kTemperatureGap);
          if (pushedDay - NightLightConfig::kTemperatureGap < newNight) {
            const std::int32_t bumpedNight =
                std::max(NightLightConfig::kTemperatureMin, pushedDay - NightLightConfig::kTemperatureGap);
            overrides.emplace_back(
                std::vector<std::string>{"nightlight", "temperature_night"}, static_cast<std::int64_t>(bumpedNight)
            );
          }
          overrides.emplace_back(
              std::vector<std::string>{"nightlight", "temperature_day"}, static_cast<std::int64_t>(pushedDay)
          );
        }
        return overrides;
      };
    }

    const SettingVisibility calendarOn = [](const Config& c) { return calendarSettings(c).enabled; };
    auto calendarRows = generateSchemaEntries(calendarSettingsSchema(), calendarSettings(cfg), {"calendar"});
    appendRow(entries, calendarRows, "enabled");
    appendRow(entries, calendarRows, "dedupe_events");
    entries.back().visibleWhen = calendarOn;
    // Week numbers are a grid decoration, so they stay available when event syncing is off.
    auto calendarTabRows = generateSchemaEntries(
        calendarTabRowsSchema(), controlCenterSettings(cfg).calendarTab,
        {"control_center", "calendar"}
    );
    appendGroup(entries, calendarTabRows, "general");
    auto reminderRows =
        generateSchemaEntries(calendarRemindersSchema(), calendarSettings(cfg).reminders, {"calendar", "reminders"});
    appendRow(entries, reminderRows, "enabled");
    entries.back().visibleWhen = calendarOn;
    const SettingVisibility remindersOn = [](const Config& c) {
      return calendarSettings(c).enabled && calendarSettings(c).reminders.enabled;
    };
    appendRow(entries, reminderRows, "default_lead_minutes");
    entries.back().visibleWhen = remindersOn;
    auto noteRows = generateSchemaEntries(notesSettingsSchema(), notesSettings(cfg), {"notes"});
    appendRow(entries, noteRows, "reminders");
    {
      // timedated keeps the RTC mode in /etc/adjtime (third line LOCAL or UTC).
      std::ifstream adjtime("/etc/adjtime");
      std::string line;
      for (int i = 0; i < 3 && std::getline(adjtime, line); ++i) {
      }
      auto e = makeEntry(
          SettingsSection::DateTime, "clock", tr("settings.datetime.local-rtc"),
          tr("settings.datetime.local-rtc-description"), {},
          ToggleSetting{
              .checked = line == "LOCAL",
              .id = "datetime.local_rtc",
              .onChange =
                  [bus = env.systemBus](bool on, std::function<void()> done) {
                    auto finish = [done = std::move(done)](sd_bus_message* result, std::string, std::string_view name) {
                      if (result == nullptr) {
                        service_notice::actionFailed(i18n::tr("settings.datetime.title"),
                                                     i18n::tr("settings.datetime.local-rtc-failed"),
                                                     NoticeTarget::SettingsPage{"date-time"}, name);
                      }
                      done();
                    };
                    if (bus == nullptr) {
                      finish(nullptr, {}, {});
                      return;
                    }
                    dbus::callInteractive(
                        *bus, "org.freedesktop.timedate1", "/org/freedesktop/timedate1", "org.freedesktop.timedate1",
                        "SetLocalRTC",
                        [on](sd_bus_message* m) { return sd_bus_message_append(m, "bbb", on ? 1 : 0, 1, 1); },
                        std::move(finish)
                    );
                  },
          },
          "rtc hardware clock local time utc dual boot windows"
      );
      entries.push_back(std::move(e));
    }

    auto audioRows = generateSchemaEntries(audioSettingsSchema(), audioSettings(cfg), {"audio"});
    for (const auto* key : {"enable_overdrive", "auto_switch_hdmi", "enable_sounds"}) {
      appendRow(entries, audioRows, key);
    }
    const std::size_t soundsGatedStart = entries.size();
    for (const auto* key : {"enable_volume_sounds", "enable_notification_sounds", "enable_screenshot_sounds", "sound_volume"}) {
      appendRow(entries, audioRows, key);
    }
    for (std::size_t i = soundsGatedStart; i < entries.size(); ++i) {
      SettingVisibility prev = std::move(entries[i].visibleWhen);
      entries[i].visibleWhen = prev
          ? SettingVisibility{[prev = std::move(prev)](const Config& c) {
              return audioSettings(c).enableSounds && prev(c);
            }}
          : SettingVisibility{[](const Config& c) { return audioSettings(c).enableSounds; }};
    }
    const BrightnessConfig& brightness = brightnessSettings(cfg);
    auto brightnessRows = generateSchemaEntries(brightnessSettingsSchema(), brightness, {"brightness"}, &env);
    appendRow(entries, brightnessRows, "enable_ddcutil");
    appendRow(entries, brightnessRows, "minimum_brightness");
    appendRow(entries, brightnessRows, "sync_all_monitors");
    appendRow(entries, brightnessRows, "automatic");
    appendRow(entries, brightnessRows, "scheduled");
    // setBrightness clamps to the floor, so a scheduled level below it has no effect.
    for (const std::string_view key : {"scheduled_day", "scheduled_night"}) {
      appendRow(entries, brightnessRows, key);
      auto& slider = std::get<SliderSetting>(entries.back().control);
      slider.minValue = std::max(slider.minValue, static_cast<double>(brightness.minimumBrightness));
      slider.value = std::max(slider.value, slider.minValue);
      entries.back().visibleWhen = [](const Config& c) { return brightnessSettings(c).scheduled; };
    }
    auto bluetoothRows = generateSchemaEntries(bluetoothSettingsSchema(), bluetoothSettings(cfg), {"bluetooth"});
    appendGroup(entries, bluetoothRows, "bluetooth");
  }

  namespace {

    // The idle rules as rows, one per time and power source. Each writes a new rule list.
    void addIdleTimeRows(registry_detail::RegistryContext& ctx) {
      using i18n::tr;
      using idle_times::Kind;
      using idle_times::Source;
      using Rules = std::vector<IdleBehavior>;
      using Writes = std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>;
      static constexpr std::array<double, 11> kTimes{0, 60, 120, 180, 300, 600, 900, 1200, 1800, 3600, 7200};

      auto& entries = ctx.entries;
      const Rules& rules = idleSettings(ctx.cfg).behaviors;
      const auto& baseline = ctx.env.idleBaseline;
      const bool battery = ctx.env.systemBatteryAvailable;
      const std::vector<std::string> rulesPath{"idle", "behavior"};

      // A row counts as changed when the part it shows differs from the baseline, and undo restores only that part.
      const auto push = [&](std::string group, std::string title, std::vector<std::string> path,
                            SettingControl control, const std::string& tags, std::optional<Rules> restored) {
        entries.push_back(
            makeEntry(SettingsSection::Power, std::move(group), std::move(title), {}, std::move(path),
                      std::move(control), tags)
        );
        if (restored.has_value()) {
          entries.back().linkedPaths = {rulesPath};
          if (*restored != *baseline) {
            entries.back().resetWrites = {{rulesPath, overrideRows(*restored)}};
          }
        }
      };

      const auto timeRow = [&](std::string group, const std::string& titleKey, std::vector<std::string> path, Kind kind,
                               const std::vector<Source>& shown, Source target, const std::string& tags) {
        std::vector<double> now;
        for (const Source source : shown) {
          now.push_back(idle_times::read(rules, kind, source));
        }
        const bool mixed = std::ranges::adjacent_find(now, std::ranges::not_equal_to{}) != now.end();
        const std::string never = tr(
            kind == Kind::Lock && shouldLockAfterScreenOff(ctx.cfg) ? "settings.idle.lock-with-screen"
                                                                    : "settings.idle.never"
        );
        std::vector<SelectOption> options;
        for (const double seconds : choiceValues(kTimes, mixed ? 0.0 : now.front())) {
          options.push_back(SelectOption{
              StringUtils::formatDotDecimal(seconds),
              seconds > 0.0 ? durationLabel(std::llround(seconds)) : never,
          });
        }
        if (mixed) {
          options.push_back(SelectOption{"mixed", tr("settings.idle.mixed")});
        }
        SelectSetting select{std::move(options), mixed ? "mixed" : StringUtils::formatDotDecimal(now.front())};
        select.groupedCommit = [rules, rulesPath, kind, target](
                                   std::string_view value, const std::vector<std::string>& /*primaryPath*/
                               ) {
          const auto seconds = StringUtils::parseDotDecimal<double>(value);
          return Writes{{rulesPath, overrideRows(seconds ? idle_times::write(rules, kind, target, *seconds) : rules)}};
        };

        std::optional<Rules> restored;
        if (baseline.has_value()) {
          std::vector<double> before;
          for (const Source source : shown) {
            before.push_back(idle_times::read(*baseline, kind, source));
          }
          if (before != now) {
            if (std::ranges::adjacent_find(before, std::ranges::not_equal_to{}) == before.end()) {
              restored = idle_times::write(rules, kind, target, before.front());
            } else {
              restored = rules;
              for (std::size_t i = 0; i < shown.size(); ++i) {
                restored = idle_times::write(std::move(*restored), kind, shown[i], before[i]);
              }
            }
          }
        }
        push(std::move(group), tr(titleKey), std::move(path), std::move(select), tags, std::move(restored));
      };

      const auto sourceRows = [&](const std::string& group, const std::string& leaf, Source source) {
        timeRow(
            group, "settings.idle.screen-off-after", {"idle", "behavior", "screen_off", leaf}, Kind::ScreenOff,
            {source}, source, "idle screen off display blank timeout"
        );
        timeRow(
            group, "settings.idle.sleep-after", {"idle", "behavior", "sleep", leaf}, Kind::Sleep, {source}, source,
            "idle sleep suspend hibernate timeout"
        );
      };
      if (battery) {
        sourceRows("on-battery", "battery", Source::Battery);
        sourceRows("plugged-in", "ac", Source::Ac);
      } else {
        sourceRows("~idle-times", "always", Source::Ac);
      }

      timeRow(
          "~idle-lock", "settings.idle.lock-after", {"idle", "behavior", "lock"}, Kind::Lock,
          battery ? std::vector{Source::Battery, Source::Ac} : std::vector{Source::Ac}, Source::Both,
          "idle lock screen timeout"
      );

      const bool dims = idle_times::dims(rules, battery);
      ToggleSetting dim{.checked = dims};
      dim.groupedCommit = [rules, rulesPath, battery](bool on) {
        return Writes{{rulesPath, overrideRows(idle_times::setDim(rules, on, battery))}};
      };
      std::optional<Rules> restored;
      if (baseline.has_value() && idle_times::dims(*baseline, battery) != dims) {
        restored = idle_times::setDim(rules, !dims, battery);
      }
      push(
          "~idle-lock", tr("settings.idle.dim-first"), {"idle", "behavior", "dim"}, std::move(dim),
          "idle dim brightness", std::move(restored)
      );
    }

  } // namespace

  void registry_detail::add_power_settings(RegistryContext& ctx) {
    using i18n::tr;
    const auto& cfg = ctx.cfg;
    auto& entries = ctx.entries;

    // Power
    entries.push_back(makeEntry(
        SettingsSection::Power, "session-panel", tr("settings.schema.power.session-actions.label"),
        tr("settings.schema.power.session-actions.description"), {"shell", "session", "actions"},
        SessionPanelActionsSetting{.items = sessionSettings(cfg).actions},
        "session panel power menu logout reboot shutdown lock command actions order"
    ));

    // Idle
    auto idleRows = generateSchemaEntries(idleSettingsSchema(), idleSettings(cfg), {"idle"}, &ctx.env);
    for (auto& row : idleRows) {
      if (row.path.back() == "leave_delay_seconds") {
        std::get<StepperSetting>(row.control).valueSuffix = " " + tr("settings.schema.idle.leave-delay.suffix");
      }
    }
    addIdleTimeRows(ctx);
    appendRow(entries, idleRows, "on_leave");
    appendRow(entries, idleRows, "leave_delay_seconds");
    appendRow(entries, idleRows, "wake_on_approach");

    // Hooks
    auto hookGroup = [](HookKind kind) -> std::string {
      switch (kind) {
      case HookKind::Started:
      case HookKind::SessionLocked:
      case HookKind::SessionUnlocked:
      case HookKind::LoggingOut:
      case HookKind::Rebooting:
      case HookKind::ShuttingDown:
        return "lifecycle";
      case HookKind::WallpaperChanged:
      case HookKind::ColorsChanged:
      case HookKind::ThemeModeChanged:
        return "theme";
      case HookKind::WifiEnabled:
      case HookKind::WifiDisabled:
      case HookKind::BluetoothEnabled:
      case HookKind::BluetoothDisabled:
        return "network";
      case HookKind::BatteryCharging:
      case HookKind::BatteryDischarging:
      case HookKind::BatteryPlugged:
      case HookKind::BatteryPercentageChanged:
      case HookKind::PowerProfileChanged:
        return "power";
      case HookKind::Count:
        break;
      }
      return "general";
    };

    auto hookTags = [](HookKind kind) -> std::string {
      std::string tags = "hook command script exec event trigger";
      if (kind == HookKind::BatteryCharging
          || kind == HookKind::BatteryDischarging
          || kind == HookKind::BatteryPlugged
          || kind == HookKind::BatteryPercentageChanged) {
        tags += " battery power";
      }
      if (kind == HookKind::PowerProfileChanged) {
        tags += " power profile performance balanced saver";
      }
      if (kind == HookKind::WallpaperChanged || kind == HookKind::ColorsChanged || kind == HookKind::ThemeModeChanged) {
        tags += " wallpaper colors theme mode light dark auto";
      }
      if (kind == HookKind::WifiEnabled
          || kind == HookKind::WifiDisabled
          || kind == HookKind::BluetoothEnabled
          || kind == HookKind::BluetoothDisabled) {
        tags += " network wifi bluetooth";
      }
      if (kind == HookKind::SessionLocked
          || kind == HookKind::SessionUnlocked
          || kind == HookKind::LoggingOut
          || kind == HookKind::Rebooting
          || kind == HookKind::ShuttingDown
          || kind == HookKind::Started) {
        tags += " session startup";
      }
      return tags;
    };

    const HooksConfig& hooks = hooksSettings(cfg);
    for (const auto& kind : kHookKinds) {
      const auto index = static_cast<std::size_t>(kind.value);
      const std::string key(kind.key);
      const std::string baseKey = "settings.schema.hooks.events." + i18n::keySegment(key);
      const std::string hookCmd = hooks.commands[index].empty() ? "" : hooks.commands[index][0];
      entries.push_back(makeEntry(
          SettingsSection::Hooks, hookGroup(kind.value), tr(baseKey + ".label"), tr(baseKey + ".description"),
          {"hooks", key},
          TextSetting{
              .value = hookCmd,
              .placeholder = tr("settings.schema.hooks.command-placeholder"),
              .width = 320.0F,
              .browseFileExtensions = {}
          },
          hookTags(kind.value)
      ));
    }
  }

  void registry_detail::add_notifications_settings(RegistryContext& ctx) {
    using i18n::tr;
    const auto& cfg = ctx.cfg;
    auto& entries = ctx.entries;

    // Notifications
    const NotificationSettings& notification = notificationSettings(cfg);
    auto notificationRows = generateSchemaEntries(notificationSettingsSchema(), notification, {"notification"});
    appendGroup(entries, notificationRows, "general");
    appendGroup(entries, notificationRows, "history");
    appendRow(entries, notificationRows, "history_retention_hours");
    static constexpr std::array<double, 5> kRetentionHours{0, 24, 72, 168, 720};
    entries.back().control = durationSelect(
        kRetentionHours, notification.historyRetentionHours, 3600, tr("settings.options.duration.forever")
    );
    entries.back().visibleWhen = [](const Config& c) { return notificationSettings(c).keepDismissedInHistory; };
    // Each Focus has a sub-page: what breaks through it, and when it comes on by itself.
    std::vector<SelectOption> apps;
    for (const DesktopEntry& entry : desktopEntries()) {
      if (!entry.noDisplay && !entry.hidden) {
        apps.push_back({.value = focus::identity(entry.id, "", "", ""), .label = entry.name, .description = {}});
      }
    }
    std::ranges::sort(apps, {}, &SelectOption::label);
    constexpr std::array<std::string_view, 7> kDays{"sun", "mon", "tue", "wed", "thu", "fri", "sat"};
    std::vector<SelectOption> days;
    for (const std::string_view day : kDays) {
      days.push_back({.value = std::string(day), .label = tr("settings.focus.days." + std::string(day)), .description = {}});
    }
    for (const focus::Focus& mode : focus::builtInFocuses()) {
      const auto rules = std::ranges::find(notification.focusFilters, mode.id, &FocusRules::name);
      const FocusRules set = rules != notification.focusFilters.end() ? *rules : FocusRules{};
      const auto trigger = std::ranges::find(notification.focusTriggers, mode.id, &FocusTrigger::name);
      const FocusTrigger schedule = trigger != notification.focusTriggers.end() ? *trigger : FocusTrigger{};
      const std::string tags = "focus do not disturb dnd " + mode.id;
      const std::string name = mode.id == "dnd" ? tr("control-center.detail.focus.dnd") : mode.name;
      const std::string detail = "focus:" + name + "\t" + mode.id;
      const auto add = [&](const char* group, const char* key, std::vector<std::string> path, SettingControl control, const char* more) {
        entries.push_back(makeEntry(SettingsSection::Notifications, group, tr("settings.focus." + std::string(key) + ".label"),
                                    tr("settings.focus." + std::string(key) + ".description"), std::move(path),
                                    std::move(control), tags + " " + more));
        entries.back().detail = detail;
      };
      const std::vector<std::string> at{"notification", "focus", mode.id};
      const std::vector<std::string> when{"notification", "focus_trigger", mode.id};
      const auto under = [](std::vector<std::string> base, const char* key) {
        base.emplace_back(key);
        return base;
      };
      if (ctx.env.openDetail) {
        const std::string allowed = set.apps.empty()
            ? tr("settings.focus.summary-none")
            : i18n::trp("settings.focus.summary-apps", static_cast<long>(set.apps.size()));
        const bool timed = !schedule.start.empty() && !schedule.end.empty();
        entries.push_back(makeEntry(
            SettingsSection::Notifications, "focus", name,
            timed ? std::format("{} · {} – {}", allowed, schedule.start, schedule.end) : allowed, at,
            ButtonSetting{
                .label = tr("settings.focus.choose"), .action = [open = ctx.env.openDetail, detail] { open(detail); }
            },
            tags + " schedule apps break through"
        ));
        entries.back().linkedPaths = {when};
      }
      add("focus-breaks", "apps", under(at, "apps"), ListSetting{.items = set.apps, .suggestedOptions = apps}, "apps allow break through");
      add("focus-breaks", "calls", under(at, "calls"),
          SelectSetting{.options = {{.value = "everyone", .label = tr("settings.focus.calls.everyone"), .description = {}},
                                    {.value = "contacts", .label = tr("settings.focus.calls.contacts"), .description = {}},
                                    {.value = "nobody", .label = tr("settings.focus.calls.nobody"), .description = {}}},
                        .selectedValue = set.calls.empty() ? "everyone" : set.calls, .segmented = true},
          "phone calls people contacts");
      add("focus-breaks", "repeated-calls", under(at, "repeated_calls"), ToggleSetting{.checked = set.repeatedCalls}, "phone calls twice");
      add("focus-breaks", "time-sensitive", under(at, "time_sensitive"), ToggleSetting{.checked = set.timeSensitive}, "critical alarm urgent");
      add("focus-schedule", "start", under(when, "start"), TextSetting{.value = schedule.start, .placeholder = "22:00"}, "schedule time");
      add("focus-schedule", "end", under(when, "end"), TextSetting{.value = schedule.end, .placeholder = "7:00"}, "schedule time");
      add("focus-schedule", "days", under(when, "days"),
          MultiSelectSetting{.options = days,
                             .selectedValues = schedule.days.empty() ? std::vector<std::string>(kDays.begin(), kDays.end()) : schedule.days,
                             .requireAtLeastOne = true},
          "schedule week");
    }
    entries.push_back(makeEntry(
        SettingsSection::Notifications, "apps", tr("settings.schema.notifications.filters.label"),
        tr("settings.schema.notifications.filters.description"), {"notification", "filter"},
        NotificationFiltersSetting{.items = notification.filters},
        "rule filter blacklist block mute silence toast pop-up history sound dnd bypass do not disturb app name desktop "
        "entry category urgency priority"
    ));
  }

} // namespace settings
