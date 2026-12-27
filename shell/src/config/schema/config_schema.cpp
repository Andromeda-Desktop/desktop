#include "config/schema/config_schema.h"

#include "config/config_types.h"
#include "config/desktop_widget_form.h"
#include "config/schema/config_sections.h"
#include "config/schema/diagnostics.h"
#include "config/schema/engine.h"
#include "config/schema/ranges.h"
#include "core/input/key_chord.h"
#include "notification/notification_filter.h"
#include "scripting/plugin_id.h"
#include "util/file_utils.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace noctalia::config::schema {

  namespace {
    template <typename Struct, typename Enum, std::size_t N>
    Field<Struct> enumArrayField(
        std::vector<Enum> Struct::* member, std::string_view key, const EnumOption<Enum> (&options)[N],
        std::optional<Enum> fallbackIfEmpty
    );
  }

  const Schema<AudioConfig>& audioSchema() {
    const auto sound = [](std::string_view label) {
      return RowSpec{.section = "services", .group = "audio", .label = label, .tags = "sound"};
    };
    static const Schema<AudioConfig> s = {
        field(
            &AudioConfig::enableOverdrive, "enable_overdrive",
            RowSpec{.section = "services", .group = "audio", .label = "services.audio-overdrive", .tags = "volume"}
        ),
        field(
            &AudioConfig::enableSounds, "enable_sounds",
            RowSpec{.section = "services", .group = "audio", .label = "services.shell-sounds", .tags = "sound"}
        ),
        field(&AudioConfig::enableVolumeSounds, "enable_volume_sounds", sound("services.volume-sounds")),
        field(
            &AudioConfig::enableNotificationSounds, "enable_notification_sounds", sound("services.notification-sounds")
        ),
        field(&AudioConfig::enableScreenshotSounds, "enable_screenshot_sounds", sound("services.screenshot-sounds")),
        field(
            &AudioConfig::soundVolume, "sound_volume", kUnitRange,
            RowSpec{
                .kind = RowSpec::Kind::Slider,
                .section = "services",
                .group = "audio",
                .label = "services.sound-volume",
                .tags = "sound",
            }
        ),
        field(
            &AudioConfig::autoSwitchHdmi, "auto_switch_hdmi",
            RowSpec{
                .section = "services",
                .group = "audio",
                .label = "services.audio-hdmi-switch",
                .tags = "device-desktop",
            }
        ),
    };
    return s;
  }

  const Schema<WeatherConfig>& weatherSchema() {
    static const Schema<WeatherConfig> s = {
        field(
            &WeatherConfig::enabled, "enabled",
            RowSpec{.section = "location", .group = "weather", .label = "services.weather", .tags = "forecast"}
        ),
        field(
            &WeatherConfig::unit, "unit",
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "location",
                .group = "weather",
                .label = "services.weather-unit",
                .tags = "temperature",
                .segmented = true,
                .choices = {{"metric", "settings.options.weather.unit.metric"},
                            {"imperial", "settings.options.weather.unit.imperial"}},
            }
        ),
    };
    return s;
  }

  namespace {
    // Concrete ColorSpec stored as a config string; always emitted. A present
    // non-string value is a hard error (mirrors colorStringValue).
    // Define before all the schema, so colorField can be use when needs.
    template <typename Struct>
    Field<Struct> colorField(ColorSpec Struct::* member, std::string_view key, std::optional<RowSpec> row = std::nullopt) {
      return custom<Struct>(
          key,
          [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics&) {
            if (!tbl.contains(key)) {
              return;
            }
            auto v = tbl[key].value<std::string>();
            if (!v) {
              throw std::runtime_error(joinPath(parentPath, key) + ": expected string ColorSpec");
            }
            out.*member = colorSpecFromConfigString(*v, joinPath(parentPath, key));
          },
          [member, key](toml::table& tbl, const Struct& in) {
            tbl.insert_or_assign(key, colorSpecToConfigString(in.*member));
          },
          std::move(row)
      );
    }
  } // namespace

  const Schema<OsdConfig>& osdSchema() {
    static const Schema<OsdConfig> s = {
        field(
            &OsdConfig::enabled, "enabled",
            RowSpec{
                .section = "notifications",
                .group = "osd",
                .label = "shell.osd-enabled",
                .tags = "hud overlay master enable disable all",
            }
        ),
    };
    return s;
  }

  const Schema<LockscreenConfig>& lockscreenSchema() {
    const auto lock = [](std::string_view label, std::string_view tags, RowSpec::Kind kind = RowSpec::Kind::Toggle) {
      return RowSpec{.kind = kind, .section = "security", .group = "lock-screen", .label = label, .tags = tags};
    };
    const auto needing = [](RowSpec row, RowSpec::Needs sensor) {
      row.hideWithout = sensor;
      return row;
    };
    const auto lockSelect = [&](std::string_view label, std::string_view tags, std::vector<RowSpec::Choice> choices,
                                bool segmented = false) {
      auto row = lock(label, tags, RowSpec::Kind::Select);
      row.segmented = segmented;
      row.choices = std::move(choices);
      return row;
    };
    static const Schema<LockscreenConfig> s = {
        field(
            &LockscreenConfig::enabled, "enabled",
            RowSpec{.section = "security", .group = "lock-screen", .label = "lockscreen.enabled", .tags = "lock screen session"}
        ),
        field(
            &LockscreenConfig::lockBeforeSuspend, "lock_before_suspend",
            lock("lockscreen.lock-before-suspend", "lock screen before suspend sleep lid close prepareforsleep")
        ),
        field(
            &LockscreenConfig::lockAfterScreenOff, "lock_after_screen_off",
            lock("lockscreen.lock-after-screen-off", "lock screen password after screen off blank idle dpms wake")
        ),
        field(&LockscreenConfig::dnd, "dnd", lock("lockscreen.dnd", "lock screen do not disturb dnd notifications")),
        field(
            &LockscreenConfig::gracePeriodSeconds, "grace_period_seconds", Range<std::int64_t>{0, 60},
            lock(
                "lockscreen.grace-period", "lock screen grace period passwordless unlock keypress mouse movement",
                RowSpec::Kind::Stepper
            )
        ),
        field(
            &LockscreenConfig::fingerprint, "fingerprint",
            needing(lock("lockscreen.fingerprint", "lock screen fingerprint fprintd biometric"), RowSpec::Needs::Fingerprint)
        ),
        field(
            &LockscreenConfig::face, "face",
            needing(lock("lockscreen.face", "lock screen face unlock camera gaze biometric"), RowSpec::Needs::Face)
        ),
        field(
            &LockscreenConfig::faceOnRequest, "face_on_request",
            needing(
                lock("lockscreen.face-on-request", "lock screen face unlock tap request camera privacy"),
                RowSpec::Needs::Face
            )
        ),
        field(
            &LockscreenConfig::theme, "theme",
            lockSelect(
                "lockscreen.theme", "lock screen style ryoku andromeda classic look theme",
                {{"andromeda", "settings.schema.lockscreen.theme.andromeda"},
                 {"ryoku", "settings.schema.lockscreen.theme.ryoku"}},
                true
            )
        ),
        field(
            &LockscreenConfig::layout, "layout",
            lockSelect(
                "lockscreen.layout", "lock screen layout centered glance split minimal",
                {{"centered", "settings.schema.lockscreen.layout.centered"},
                 {"glance", "settings.schema.lockscreen.layout.glance"},
                 {"split", "settings.schema.lockscreen.layout.split"},
                 {"minimal", "settings.schema.lockscreen.layout.minimal"}}
            )
        ),
        field(
            &LockscreenConfig::notificationContent, "notification_content",
            lockSelect(
                "lockscreen.notification-content", "lock screen notification content privacy preview",
                {{"hidden", "settings.schema.lockscreen.notification-content.hidden"},
                 {"shown", "settings.schema.lockscreen.notification-content.shown"}}
            )
        ),
        field(
            &LockscreenConfig::ownerMessage, "owner_message",
            lock("lockscreen.owner-message", "lock screen owner message lost found contact", RowSpec::Kind::Text)
        ),
        field(
            &LockscreenConfig::logo, "logo",
            lock("lockscreen.logo", "lock screen andromeda logo animation eye login startup wake")
        ),
        field(
            &LockscreenConfig::greeting, "greeting",
            lock("lockscreen.greeting", "lock screen greeting hello welcome text animation")
        ),
        field(
            &LockscreenConfig::greetingText, "greeting_text",
            lock("lockscreen.greeting-text", "lock screen greeting hello welcome text", RowSpec::Kind::Text)
        ),
        field(
            &LockscreenConfig::greetingFont, "greeting_font",
            lockSelect(
                "lockscreen.greeting-font", "lock screen greeting font handwriting script",
                {{"flowing", "settings.schema.lockscreen.greeting-font.flowing"},
                 {"handwritten", "settings.schema.lockscreen.greeting-font.handwritten"},
                 {"elegant", "settings.schema.lockscreen.greeting-font.elegant"},
                 {"brush", "settings.schema.lockscreen.greeting-font.brush"},
                 {"serif", "settings.schema.lockscreen.greeting-font.serif"},
                 {"rounded", "settings.schema.lockscreen.greeting-font.rounded"},
                 {"clock", "settings.schema.lockscreen.greeting-font.clock"}}
            )
        ),
        field(
            &LockscreenConfig::greetingAnimation, "greeting_animation",
            lockSelect(
                "lockscreen.greeting-animation", "lock screen greeting animation write rise blur type shimmer",
                {{"write", "settings.schema.lockscreen.greeting-animation.write"},
                 {"rise", "settings.schema.lockscreen.greeting-animation.rise"},
                 {"blur", "settings.schema.lockscreen.greeting-animation.blur"},
                 {"type", "settings.schema.lockscreen.greeting-animation.type"},
                 {"shimmer", "settings.schema.lockscreen.greeting-animation.shimmer"}}
            )
        ),
        field(
            &LockscreenConfig::greetingAfter, "greeting_after",
            lockSelect(
                "lockscreen.greeting-after", "lock screen greeting stay fade",
                {{"stay", "settings.schema.lockscreen.greeting-after.stay"},
                 {"fade", "settings.schema.lockscreen.greeting-after.fade"}},
                true
            )
        ),
        field(
            &LockscreenConfig::greetingOnStartup, "greeting_on_startup",
            lock("lockscreen.greeting-on-startup", "lock screen greeting startup login boot")
        ),
        field(
            &LockscreenConfig::greetingOnWake, "greeting_on_wake",
            lock("lockscreen.greeting-on-wake", "lock screen greeting wake sleep resume")
        ),
        field(
            &LockscreenConfig::greetingOnLock, "greeting_on_lock",
            lock("lockscreen.greeting-on-lock", "lock screen greeting every lock idle")
        ),
        field(
            &LockscreenConfig::clockStyle, "clock_style",
            [&] {
              auto row = lock("lockscreen.clock-style", "lock screen clock style font", RowSpec::Kind::Select);
              row.options = RowSpec::Options::ClockStyles;
              return row;
            }()
        ),
        field(&LockscreenConfig::clockSize, "clock_size"),
        retiredField<LockscreenConfig>("clock_format_24h"),
        field(&LockscreenConfig::clockSeconds, "clock_seconds"),
        field(&LockscreenConfig::clockWeight, "clock_weight", Range<std::int64_t>{0, 1000}),
        field(&LockscreenConfig::clockWidth, "clock_width", Range<std::int64_t>{0, 200}),
        field(&LockscreenConfig::clockRound, "clock_round", Range<std::int64_t>{-1, 100}),
        field(&LockscreenConfig::clockSlant, "clock_slant", Range<std::int64_t>{0, 15}),
        field(&LockscreenConfig::clockMaterial, "clock_material"),
        field(&LockscreenConfig::clockColor, "clock_color"),
        field(&LockscreenConfig::clockMotion, "clock_motion"),
        field(&LockscreenConfig::widgets, "widgets"),
        field(&LockscreenConfig::bottomSlot, "bottom_slot"),
        field(
            &LockscreenConfig::allowEmptyPassword, "allow_empty_password",
            lock("lockscreen.allow-empty-password", "lock screen empty password security key pam")
        ),
        enumArrayField(
            &LockscreenConfig::transitions, "transition", kLockscreenTransitions, std::optional<LockscreenTransition>{}
        ),
        field(
            &LockscreenConfig::blurIntensity, "blur_intensity", kUnitRange,
            lock("lockscreen.blur-intensity", "lock screen blur", RowSpec::Kind::Slider)
        ),
        field(
            &LockscreenConfig::tintIntensity, "tint_intensity", kUnitRange,
            lock("lockscreen.tint-intensity", "lock screen tint", RowSpec::Kind::Slider)
        ),
        pathStringField(&LockscreenConfig::wallpaper, "wallpaper"),
        field(&LockscreenConfig::wallpaperOutputs, "wallpaper_outputs"),
    };
    return s;
  }

  namespace {
    const Schema<SystemConfig::BackgroundConfig>& systemBackgroundSchema() {
      static const Schema<SystemConfig::BackgroundConfig> s = {
          field(
              &SystemConfig::BackgroundConfig::warn, "warn",
              RowSpec{
                  .section = "system",
                  .group = "monitor",
                  .label = "services.background-warning",
                  .tags = "activity background services autostart memory warning notification",
              }
          ),
          field(&SystemConfig::BackgroundConfig::memoryMb, "memory_mb", Range<std::int64_t>{50, 8192}),
          field(&SystemConfig::BackgroundConfig::minUptimeMinutes, "min_uptime_minutes", Range<std::int64_t>{1, 1440}),
      };
      return s;
    }
  } // namespace

  const Schema<SystemConfig>& systemSchema() {
    static const Schema<SystemConfig> s = {
        subTable(&SystemConfig::background, "background", systemBackgroundSchema()),
    };
    return s;
  }

  const Schema<NightLightConfig>& nightlightSchema() {
    static const Schema<NightLightConfig> s = {
        field(
            &NightLightConfig::enabled, "enabled",
            RowSpec{
                .section = "location",
                .group = "night-light",
                .label = "services.night-light",
                .tags = "nightlight",
                .needs = RowSpec::Needs::GammaControl,
                .missingKey = "requires-gamma-control",
            }
        ),
        field(
            &NightLightConfig::force, "force",
            RowSpec{
                .section = "location",
                .group = "night-light",
                .label = "services.force-night-light",
                .tags = "nightlight"
            }
        ),
        field(
            &NightLightConfig::adaptive, "adaptive",
            RowSpec{
                .section = "location",
                .group = "night-light",
                .label = "services.adaptive-white-point",
                .tags = "nightlight true tone ambient white balance",
                .needs = RowSpec::Needs::GammaControl,
                .missingKey = "requires-gamma-control",
                .hideWithout = RowSpec::Needs::LightSensor,
            }
        ),
        field(
            &NightLightConfig::dayTemperature, "temperature_day", Range<std::int64_t>{NightLightConfig::kTemperatureMin, NightLightConfig::kTemperatureMax},
            RowSpec{
                .kind = RowSpec::Kind::Slider,
                .section = "location",
                .group = "night-light",
                .label = "services.day-temperature",
                .tags = "nightlight kelvin",
                .integer = true,
                .range = {static_cast<double>(NightLightConfig::kTemperatureMin),
                          static_cast<double>(NightLightConfig::kTemperatureMax),
                          static_cast<double>(NightLightConfig::kTemperatureGap)},
            }
        ),
        field(
            &NightLightConfig::nightTemperature, "temperature_night", Range<std::int64_t>{NightLightConfig::kTemperatureMin, NightLightConfig::kTemperatureMax},
            RowSpec{
                .kind = RowSpec::Kind::Slider,
                .section = "location",
                .group = "night-light",
                .label = "services.night-temperature",
                .tags = "nightlight kelvin",
                .integer = true,
                .range = {static_cast<double>(NightLightConfig::kTemperatureMin),
                          static_cast<double>(NightLightConfig::kTemperatureMax),
                          static_cast<double>(NightLightConfig::kTemperatureGap)},
            }
        ),
        // Day must lead night by at least the gap; pull night down, bumping day up
        // only if night would fall below the floor.
        finalize<NightLightConfig>([](NightLightConfig& nl, std::string_view path, Diagnostics& diag) {
          if (nl.dayTemperature - nl.nightTemperature >= NightLightConfig::kTemperatureGap) {
            return;
          }
          const std::int32_t origDay = nl.dayTemperature;
          const std::int32_t origNight = nl.nightTemperature;
          nl.nightTemperature = origDay - NightLightConfig::kTemperatureGap;
          if (nl.nightTemperature < NightLightConfig::kTemperatureMin) {
            nl.nightTemperature = NightLightConfig::kTemperatureMin;
            nl.dayTemperature = NightLightConfig::kTemperatureMin + NightLightConfig::kTemperatureGap;
          }
          diag.warn(
              std::string(path),
              std::format(
                  "temperatures must satisfy day > night (day={}K night={}K); adjusted to day={}K night={}K", origDay,
                  origNight, nl.dayTemperature, nl.nightTemperature
              )
          );
        }),
    };
    return s;
  }

  const Schema<LocationConfig>& locationSchema() {
    static const Schema<LocationConfig> s = {
        field(
            &LocationConfig::autoLocate, "auto_locate",
            RowSpec{
                .section = "location",
                .group = "location",
                .label = "services.location-auto-locate",
                .tags = "location ip geolocate gps coordinate",
            }
        ),
        field(
            &LocationConfig::address, "address",
            RowSpec{
                .kind = RowSpec::Kind::Text,
                .section = "location",
                .group = "location",
                .label = "services.location-address",
                .tags = "location address city geocode",
                .placeholderKey = "settings.schema.services.location-address.placeholder",
            }
        ),
        field(
            &LocationConfig::customSchedule, "custom_schedule",
            RowSpec{
                .section = "location",
                .group = "location",
                .label = "services.custom-schedule",
                .tags = "schedule custom time sunrise sunset",
            }
        ),
        field(
            &LocationConfig::sunset, "sunset",
            RowSpec{
                .kind = RowSpec::Kind::Text,
                .section = "location",
                .group = "location",
                .label = "services.sunset",
                .tags = "time schedule sunset",
                .placeholder = "20:30",
            }
        ),
        field(
            &LocationConfig::sunrise, "sunrise",
            RowSpec{
                .kind = RowSpec::Kind::Text,
                .section = "location",
                .group = "location",
                .label = "services.sunrise",
                .tags = "time schedule sunrise",
                .placeholder = "07:30",
            }
        ),
    };
    return s;
  }

  const Schema<NotificationFilterConfig>& notificationFilterSchema() {
    static const Schema<NotificationFilterConfig> s = {
        field(&NotificationFilterConfig::enabled, "enabled"),
        custom<NotificationFilterConfig>(
            "matches",
            [](const toml::table& tbl, NotificationFilterConfig& out, std::string_view parentPath, Diagnostics& diag) {
              if (!out.match.empty()) {
                return;
              }
              const auto* arr = tbl["matches"].as_array();
              if (arr == nullptr) {
                warnWrongType(tbl, "matches", parentPath, diag, "an array of strings");
                return;
              }
              for (const auto& token : readStringArray(*arr, joinPath(parentPath, "matches"), diag)) {
                if (StringUtils::trim(token).empty()) {
                  continue;
                }
                out.match = normalizeNotificationMatchToken(token);
                return;
              }
            },
            [](toml::table&, const NotificationFilterConfig&) {}
        ),
        field(&NotificationFilterConfig::match, "match"),
        field(&NotificationFilterConfig::matchContent, "match_content"),
        field(&NotificationFilterConfig::showToast, "show_toast"),
        field(&NotificationFilterConfig::saveHistory, "save_history"),
        field(&NotificationFilterConfig::playSound, "play_sound"),
        field(&NotificationFilterConfig::bypassDnd, "bypass_dnd"),
        field(&NotificationFilterConfig::allowPermanent, "allow_permanent"),
        field(&NotificationFilterConfig::overrideDuration, "override_duration"),
        field(&NotificationFilterConfig::allowedUrgencies, "allowed_urgencies"),
        retiredField<NotificationFilterConfig>("allow_critical"),
        finalize<NotificationFilterConfig>([](NotificationFilterConfig& filter, std::string_view, Diagnostics&) {
          filter.match = normalizeNotificationMatchToken(filter.match);
          filter.allowedUrgencies = normalizeFilterAllowedUrgencyStrings(filter.allowedUrgencies);
        }),
    };
    return s;
  }

  const Schema<FocusTriggerConfig>& focusTriggerSchema() {
    static const Schema<FocusTriggerConfig> s = {
        field(&FocusTriggerConfig::focus, "focus"),
        field(&FocusTriggerConfig::kind, "kind"),
        field(&FocusTriggerConfig::days, "days"),
        field(&FocusTriggerConfig::start, "start"),
        field(&FocusTriggerConfig::end, "end"),
        field(&FocusTriggerConfig::match, "match"),
    };
    return s;
  }

  const Schema<FocusFilterConfig>& focusFilterSchema() {
    static const Schema<FocusFilterConfig> s = {
        field(&FocusFilterConfig::wallpaper, "wallpaper"),
        field(&FocusFilterConfig::scheme, "scheme"),
        field(&FocusFilterConfig::bars, "bars"),
        field(&FocusFilterConfig::hideBadges, "hide_badges"),
        field(&FocusFilterConfig::apps, "apps"),
        field(&FocusFilterConfig::calls, "calls"),
        field(&FocusFilterConfig::repeatedCalls, "repeated_calls"),
        field(&FocusFilterConfig::timeSensitive, "time_sensitive"),
    };
    return s;
  }

  const Schema<NotificationConfig>& notificationSchema() {
    static const Schema<NotificationConfig> s = {
        field(
            &NotificationConfig::enableDaemon, "enable_daemon",
            RowSpec{.section = "notifications", .group = "general", .label = "notifications.daemon", .tags = "dbus"}
        ),
        field(
            &NotificationConfig::showAppName, "show_app_name",
            RowSpec{.section = "notifications", .group = "general", .tags = "application identity header"}
        ),
        // Retired toast keys (the island shows every notification): read and dropped so old configs load without a
        // warning.
        retiredField<NotificationConfig>("position"),
        retiredField<NotificationConfig>("layer"),
        retiredField<NotificationConfig>("scale"),
        retiredField<NotificationConfig>("width"),
        retiredField<NotificationConfig>("background_opacity"),
        retiredField<NotificationConfig>("border"),
        retiredField<NotificationConfig>("border_color"),
        retiredField<NotificationConfig>("border_width"),
        retiredField<NotificationConfig>("follow_focused_output"),
        retiredField<NotificationConfig>("offset_x"),
        retiredField<NotificationConfig>("offset_y"),
        retiredField<NotificationConfig>("monitors"),
        retiredField<NotificationConfig>("collapse_on_dismiss"),
        retiredField<NotificationConfig>("max_visible"),
        field(
            &NotificationConfig::keepDismissedInHistory, "keep_dismissed_in_history",
            RowSpec{.section = "notifications", .group = "history", .tags = "history dismissed toast remove keep"}
        ),
        field(
            &NotificationConfig::historyRetentionHours, "history_retention_hours", Range<std::int64_t>{0, 8760},
            RowSpec{
                .kind = RowSpec::Kind::Stepper,
                .section = "notifications",
                .group = "notification-more",
                .tags = "history retention hours clear",
                .suffix = "h",
            }
        ),
        custom<NotificationConfig>(
            "blacklist",
            [](const toml::table& tbl, NotificationConfig& out, std::string_view parentPath, Diagnostics& diag) {
              if (!out.filters.empty()) {
                return;
              }
              const auto* arr = tbl["blacklist"].as_array();
              if (arr == nullptr) {
                warnWrongType(tbl, "blacklist", parentPath, diag, "an array of strings");
                return;
              }
              for (const auto& token : readStringArray(*arr, joinPath(parentPath, "blacklist"), diag)) {
                if (StringUtils::trim(token).empty()) {
                  continue;
                }
                NotificationFilterConfig filter;
                filter.match = normalizeNotificationMatchToken(token);
                filter.showToast = false;
                filter.saveHistory = false;
                filter.playSound = false;
                out.filters.push_back(std::move(filter));
              }
              normalizeNotificationFilterNames(out.filters);
            },
            [](toml::table&, const NotificationConfig&) {}
        ),
        retiredField<NotificationConfig>("blacklist_allow_critical"),
        custom<NotificationConfig>(
            "filter_order", [](const toml::table&, NotificationConfig&, std::string_view, Diagnostics&) {},
            [](toml::table& tbl, const NotificationConfig& in) {
              toml::array order;
              for (const auto& filter : in.filters) {
                if (!filter.name.empty()) {
                  order.push_back(filter.name);
                }
              }
              if (!order.empty()) {
                tbl.insert_or_assign("filter_order", std::move(order));
              }
            }
        ),
        namedMap<NotificationConfig, NotificationFilterConfig>(
            &NotificationConfig::filters, "filter", notificationFilterSchema(),
            [](NotificationFilterConfig& filter, std::string_view name) { filter.name = std::string(name); },
            [](const NotificationFilterConfig& filter) { return filter.name; }
        ),
        namedMap<NotificationConfig, FocusTriggerConfig>(
            &NotificationConfig::focusTriggers, "focus_trigger", focusTriggerSchema(),
            [](FocusTriggerConfig& trigger, std::string_view name) { trigger.name = std::string(name); },
            [](const FocusTriggerConfig& trigger) { return trigger.name; }
        ),
        namedMap<NotificationConfig, FocusFilterConfig>(
            &NotificationConfig::focusFilters, "focus", focusFilterSchema(),
            [](FocusFilterConfig& filter, std::string_view name) { filter.name = std::string(name); },
            [](const FocusFilterConfig& filter) { return filter.name; }
        ),
        custom<NotificationConfig>(
            "",
            [](const toml::table& tbl, NotificationConfig& out, std::string_view parentPath, Diagnostics& diag) {
              if (const auto* arr = tbl["allowed_urgencies"].as_array()) {
                const std::vector<std::string> global = normalizeFilterAllowedUrgencyStrings(
                    readStringArray(*arr, joinPath(parentPath, "allowed_urgencies"), diag)
                );
                if (!global.empty()) {
                  for (auto& filter : out.filters) {
                    if (filter.allowedUrgencies.empty()) {
                      filter.allowedUrgencies = global;
                    }
                  }
                }
              } else {
                warnWrongType(tbl, "allowed_urgencies", parentPath, diag, "an array of strings");
              }

              const auto* orderArr = tbl["filter_order"].as_array();
              if (orderArr == nullptr) {
                warnWrongType(tbl, "filter_order", parentPath, diag, "an array of strings");
              }
              if (orderArr == nullptr || out.filters.empty()) {
                normalizeNotificationFilterNames(out.filters);
                return;
              }

              std::unordered_map<std::string, NotificationFilterConfig> byName;
              byName.reserve(out.filters.size());
              for (auto& filter : out.filters) {
                if (!filter.name.empty()) {
                  byName.emplace(filter.name, std::move(filter));
                }
              }

              std::vector<NotificationFilterConfig> ordered;
              ordered.reserve(byName.size());
              std::unordered_set<std::string> placed;
              for (const auto& name : readStringArray(*orderArr, joinPath(parentPath, "filter_order"), diag)) {
                const auto it = byName.find(name);
                if (it == byName.end()) {
                  continue;
                }
                ordered.push_back(std::move(it->second));
                placed.insert(name);
              }
              for (auto& [name, filter] : byName) {
                if (!placed.contains(name)) {
                  ordered.push_back(std::move(filter));
                }
              }
              out.filters = std::move(ordered);
              normalizeNotificationFilterNames(out.filters);
            },
            [](toml::table&, const NotificationConfig&) {}
        ),
    };
    return s;
  }

  namespace {
    const Schema<DesktopWidgetsGridState>& desktopWidgetsGridSchema() {
      static const Schema<DesktopWidgetsGridState> s = {
          field(&DesktopWidgetsGridState::visible, "visible"),
          field(&DesktopWidgetsGridState::cellSize, "cell_size", Range<std::int64_t>{8, 256}),
          field(&DesktopWidgetsGridState::majorInterval, "major_interval", Range<std::int64_t>{1, 16}),
      };
      return s;
    }
  } // namespace

  const Schema<DesktopWidgetsConfig>& desktopWidgetsSchema() {
    static const Schema<DesktopWidgetsConfig> s = {
        field(
            &DesktopWidgetsConfig::enabled, "enabled",
            RowSpec{.section = "desktop", .group = "widgets", .label = "desktop.widgets", .tags = "desktop"}
        ),
        field(&DesktopWidgetsConfig::schemaVersion, "schema_version"),
        subTable(&DesktopWidgetsConfig::grid, "grid", desktopWidgetsGridSchema()),
    };
    return s;
  }

  const Schema<LockscreenWidgetsConfig>& lockscreenWidgetsSchema() {
    static const Schema<LockscreenWidgetsConfig> s = {
        field(
            &LockscreenWidgetsConfig::enabled, "enabled",
            RowSpec{
                .section = "security",
                .group = "lock-screen",
                .label = "lockscreen.widgets",
                .tags = "lock screen widgets layout",
            }
        ),
        field(&LockscreenWidgetsConfig::schemaVersion, "schema_version"),
        subTable(&LockscreenWidgetsConfig::grid, "grid", desktopWidgetsGridSchema()),
    };
    return s;
  }

  const Schema<HotCornersConfig>& hotCornersSchema() {
    static const Schema<HotCornersConfig::Corner> cornerSchema = {
        field(&HotCornersConfig::Corner::action, "action"),
        field(&HotCornersConfig::Corner::command, "command"),
    };
    static const Schema<HotCornersConfig> s = {
        field(
            &HotCornersConfig::enabled, "enabled",
            RowSpec{
                .section = "windows",
                .group = "hot-corners",
                .label = "desktop.hot-corners-enabled",
                .tags = "hot corners trigger mouse edge screen",
            }
        ),
        field(
            &HotCornersConfig::delayMs, "delay_ms", kHotCornersDelayMsRange,
            RowSpec{
                .kind = RowSpec::Kind::Slider,
                .section = "windows",
                .group = "hot-corners",
                .label = "desktop.hot-corners-delay-ms",
                .tags = "hot corners delay hold ms timeout",
                .integer = true,
                .suffix = "ms",
            }
        ),
        subTable(&HotCornersConfig::topLeft, "top_left", cornerSchema),
        subTable(&HotCornersConfig::topRight, "top_right", cornerSchema),
        subTable(&HotCornersConfig::bottomLeft, "bottom_left", cornerSchema),
        subTable(&HotCornersConfig::bottomRight, "bottom_right", cornerSchema),
    };
    return s;
  }

  const Schema<OnScreenKeyboardConfig>& onScreenKeyboardSchema() {
    const auto row = [](std::string_view label, std::string_view tags) {
      return RowSpec{.section = "desktop", .group = "on-screen-keyboard", .label = label, .tags = tags};
    };
    const auto select = [&](std::string_view label, std::string_view tags, std::vector<RowSpec::Choice> choices) {
      auto spec = row(label, tags);
      spec.kind = RowSpec::Kind::Select;
      spec.segmented = true;
      spec.choices = std::move(choices);
      return spec;
    };
    static const Schema<OnScreenKeyboardConfig> s = {
        field(
            &OnScreenKeyboardConfig::enabled, "enabled",
            row("on-screen-keyboard.enabled", "on-screen keyboard touch virtual osk tablet lock login")
        ),
        field(
            &OnScreenKeyboardConfig::design, "design",
            select(
                "on-screen-keyboard.design", "on-screen keyboard deck pocket size small full",
                {{"deck", "settings.schema.on-screen-keyboard.design.deck"},
                 {"pocket", "settings.schema.on-screen-keyboard.design.pocket"}}
            )
        ),
        field(
            &OnScreenKeyboardConfig::look, "look",
            select(
                "on-screen-keyboard.look", "on-screen keyboard look backlit clear glass light",
                {{"backlit", "settings.schema.on-screen-keyboard.look.backlit"},
                 {"clear", "settings.schema.on-screen-keyboard.look.clear"}}
            )
        ),
        enumField(
            &OnScreenKeyboardConfig::open, "open", kOnScreenKeyboardOpens,
            select(
                "on-screen-keyboard.open", "on-screen keyboard open automatically touch tap click mouse text field", {}
            )
        ),
    };
    return s;
  }

  namespace {
    template <typename Struct>
    Field<Struct>
    optionalFloatField(
        std::optional<float> Struct::* member, std::string_view key, std::optional<Range<float>> range = std::nullopt
    );

    const Schema<BrightnessMonitorOverride>& brightnessMonitorSchema() {
      static const Schema<BrightnessMonitorOverride> s = {
          field(&BrightnessMonitorOverride::match, "match"),
          optionalEnumField(&BrightnessMonitorOverride::backend, "backend", kBrightnessBackendPreferences),
          field(&BrightnessMonitorOverride::backlightDevice, "backlight_device"),
          field(&BrightnessMonitorOverride::ddcBus, "ddc_bus"),
          optionalFloatField(&BrightnessMonitorOverride::scheduledDay, "scheduled_day", kUnitRange),
          optionalFloatField(&BrightnessMonitorOverride::scheduledNight, "scheduled_night", kUnitRange),
      };
      return s;
    }

    const Schema<BatteryDeviceWarningThreshold>& batteryDeviceSchema() {
      static const Schema<BatteryDeviceWarningThreshold> s = {
          field(&BatteryDeviceWarningThreshold::warningThreshold, "warning_threshold", kBatteryWarningThresholdRange),
      };
      return s;
    }
  } // namespace

  const Schema<BrightnessConfig>& brightnessSchema() {
    static const Schema<BrightnessConfig> s = {
        field(
            &BrightnessConfig::enableDdcutil, "enable_ddcutil",
            RowSpec{
                .section = "services",
                .group = "brightness",
                .label = "services.ddcutil",
                .tags = "monitor ddcutil",
                .needs = RowSpec::Needs::Ddcutil,
                .missingKey = "requires-ddcutil",
            }
        ),
        field(
            &BrightnessConfig::syncBrightnessOfAllMonitors, "sync_all_monitors",
            RowSpec{
                .section = "services",
                .group = "brightness",
                .label = "services.sync-monitor-brightness",
                .tags = "monitor brightness",
            }
        ),
        field(&BrightnessConfig::ddcutilIgnoreMmids, "ignore_mmids"),
        field(
            &BrightnessConfig::minimumBrightness, "minimum_brightness", kUnitRange,
            RowSpec{
                .kind = RowSpec::Kind::Slider,
                .section = "services",
                .group = "brightness",
                .label = "services.minimum-brightness",
                .tags = "floor clamp",
            }
        ),
        field(
            &BrightnessConfig::automatic, "automatic",
            RowSpec{
                .section = "services",
                .group = "brightness",
                .label = "services.automatic-brightness",
                .tags = "ambient light sensor auto adaptive",
                .hideWithout = RowSpec::Needs::LightSensor,
            }
        ),
        field(
            &BrightnessConfig::scheduled, "scheduled",
            RowSpec{
                .section = "services",
                .group = "brightness",
                .label = "services.scheduled-brightness",
                .tags = "schedule sunrise sunset night day dim",
            }
        ),
        field(
            &BrightnessConfig::scheduledDay, "scheduled_day", kUnitRange,
            RowSpec{
                .kind = RowSpec::Kind::Slider,
                .section = "services",
                .group = "brightness",
                .label = "services.scheduled-day-brightness",
                .tags = "schedule day sunrise",
            }
        ),
        field(
            &BrightnessConfig::scheduledNight, "scheduled_night", kUnitRange,
            RowSpec{
                .kind = RowSpec::Kind::Slider,
                .section = "services",
                .group = "brightness",
                .label = "services.scheduled-night-brightness",
                .tags = "schedule night sunset dim",
            }
        ),
        // Map key seeds `match`; an explicit `match` key inside overrides it.
        namedMap<BrightnessConfig, BrightnessMonitorOverride>(
            &BrightnessConfig::monitorOverrides, "monitor", brightnessMonitorSchema(),
            [](BrightnessMonitorOverride& o, std::string_view name) { o.match = std::string(name); },
            [](const BrightnessMonitorOverride& o) { return o.match; }
        ),
    };
    return s;
  }

  const Schema<BatteryConfig>& batterySchema() {
    // Values are power-profiles-daemon profile names; empty keeps the current profile.
    const auto batteryProfileRow = [](std::string_view label, std::string_view tags) {
      return RowSpec{
          .kind = RowSpec::Kind::Select,
          .section = "system",
          .group = "battery",
          .label = label,
          .tags = tags,
          .choices = {{"", "settings.schema.system.battery-profile.keep"},
                      {"power-saver", "power.profiles.power-saver"},
                      {"balanced", "power.profiles.balanced"},
                      {"performance", "power.profiles.performance"}},
          .clearOnEmpty = true,
      };
    };
    static const Schema<BatteryConfig> s = {
        field(
            &BatteryConfig::warningThreshold, "warning_threshold", kBatteryWarningThresholdRange,
            RowSpec{
                .kind = RowSpec::Kind::Slider,
                .section = "system",
                .group = "battery",
                .label = "system.battery-warning-threshold",
                .tags = "battery low warning threshold notification",
            }
        ),
        field(
            &BatteryConfig::profileOnAc, "profile_on_ac",
            batteryProfileRow("system.battery-profile-on-ac", "power mode profile charger plugged ac")
        ),
        field(
            &BatteryConfig::profileOnBattery, "profile_on_battery",
            batteryProfileRow("system.battery-profile-on-battery", "power mode profile battery unplugged")
        ),
        // selector comes only from the map key; empty selectors are dropped.
        namedMap<BatteryConfig, BatteryDeviceWarningThreshold>(
            &BatteryConfig::deviceThresholds, "device", batteryDeviceSchema(),
            [](BatteryDeviceWarningThreshold& d, std::string_view name) { d.selector = std::string(name); },
            [](const BatteryDeviceWarningThreshold& d) { return d.selector; }, /*readSkipEmptyName=*/true
        ),
    };
    return s;
  }

  const Schema<BluetoothConfig>& bluetoothSchema() {
    static const Schema<BluetoothConfig> s = {
        field(
            &BluetoothConfig::connectWhenEnabled, "connect_when_enabled",
            RowSpec{
                .section = "services",
                .group = "bluetooth",
                .label = "services.bluetooth-connect-when-enabled",
                .tags = "bluetooth reconnect connect trusted paired devices startup resume",
            }
        ),
        field(
            &BluetoothConfig::connectionNotifications, "connection_notifications",
            RowSpec{
                .section = "services",
                .group = "bluetooth",
                .label = "services.bluetooth-connection-notifications",
                .tags = "bluetooth device connect disconnect notification",
            }
        ),
    };
    return s;
  }

  namespace {
    const Schema<ControlCenterConfig::CalendarTabConfig>& calendarTabSchema() {
      static const Schema<ControlCenterConfig::CalendarTabConfig> s = {
          field(&ControlCenterConfig::CalendarTabConfig::showEventsCard, "show_events_card"),
          field(&ControlCenterConfig::CalendarTabConfig::nepaliCalendar, "nepali_calendar"),
          field(
              &ControlCenterConfig::CalendarTabConfig::showWeekNumbers, "show_week_numbers",
              RowSpec{
                  .section = "calendar",
                  .group = "general",
                  .label = "services.calendar-week-numbers",
                  .tags = "calendar week numbers iso",
              }
          ),
      };
      return s;
    }

  } // namespace

  const Schema<ControlCenterConfig>& controlCenterSchema() {
    static const Schema<ControlCenterConfig> s = {
        // Retired keys (no sidebar; the sheet has a fixed width): read and dropped so old configs load without a warning.
        retiredField<ControlCenterConfig>("sidebar"),
        retiredField<ControlCenterConfig>("sidebar_section"),
        retiredField<ControlCenterConfig>("width"),
        retiredField<ControlCenterConfig>("hidden_tabs"),
        retiredField<ControlCenterConfig>("show_shortcut_labels"),
        retiredField<ControlCenterConfig>("show_session_button"),
        retiredField<ControlCenterConfig>("circular_avatar"),
        retiredField<ControlCenterConfig>("show_avatar_border"),
        field(&ControlCenterConfig::quickTiles, "quick_tiles"),
        subTable(&ControlCenterConfig::calendarTab, "calendar", calendarTabSchema()),
        retiredField<ControlCenterConfig>("media"),
        retiredField<ControlCenterConfig>("shortcuts"),
    };
    return s;
  }

  namespace {
    const Schema<PluginSourceConfig>& pluginSourceSchema() {
      static const Schema<PluginSourceConfig> s = {
          field(&PluginSourceConfig::name, "name"),
          enumField(&PluginSourceConfig::kind, "kind", kPluginSourceKinds),
          field(&PluginSourceConfig::location, "location"),
          field(&PluginSourceConfig::enabled, "enabled"),
          finalize<PluginSourceConfig>([](PluginSourceConfig& src, std::string_view parentPath, Diagnostics& diag) {
            if (!src.name.empty() && !isValidPluginSourceName(src.name)) {
              diag.warn(
                  joinPath(parentPath, "name"),
                  "invalid plugin source name; use letters, digits, '.', '_' or '-', starting with a letter or digit"
              );
            }
          }),
      };
      return s;
    }
  } // namespace

  const Schema<PluginsConfig>& pluginsSchema() {
    static const Schema<PluginsConfig> s = {
        arrayOf<PluginsConfig, PluginSourceConfig>(
            &PluginsConfig::sources, "source", pluginSourceSchema(),
            [](const PluginSourceConfig& src) { return isValidPluginSourceName(src.name); }
        ),
        field(&PluginsConfig::enabled, "enabled"),
        // auto_update accepts only "all"|"official"|"none"
        custom<PluginsConfig>(
            "auto_update",
            [](const toml::table& tbl, PluginsConfig& out, std::string_view parentPath, Diagnostics& diag) {
              if (auto v = tbl["auto_update"].value<std::string>()) {
                const std::string trimmed = StringUtils::trim(*v);
                if (auto parsed = enumFromKey(kPluginAutoUpdateModes, trimmed)) {
                  out.autoUpdate = *parsed;
                } else {
                  diag.error(
                      joinPath(parentPath, "auto_update"), "unknown value \"" + *v + "\"; expected all|official|none"
                  );
                }
              } else if (tbl.contains("auto_update")) {
                diag.error(joinPath(parentPath, "auto_update"), "expected all|official|none");
              }
            },
            [](toml::table& tbl, const PluginsConfig& in) {
              tbl.insert_or_assign("auto_update", std::string(enumToKey(kPluginAutoUpdateModes, in.autoUpdate)));
            }
        ),
        finalize<PluginsConfig>([](PluginsConfig& plugins, std::string_view parentPath, Diagnostics& diag) {
          for (auto it = plugins.enabled.begin(); it != plugins.enabled.end();) {
            if (scripting::isValidPluginId(*it)) {
              ++it;
              continue;
            }
            diag.warn(joinPath(parentPath, "enabled"), "invalid plugin id \"" + *it + "\"; expected author/plugin");
            it = plugins.enabled.erase(it);
          }
          // Duplicate names would share one checkout on disk: keep the first, error on the rest.
          std::unordered_set<std::string> seen;
          for (auto it = plugins.sources.begin(); it != plugins.sources.end();) {
            if (seen.insert(it->name).second) {
              ++it;
              continue;
            }
            diag.error(
                joinPath(parentPath, "source"),
                "duplicate plugin source name \"" + it->name + "\"; source names must be unique"
            );
            it = plugins.sources.erase(it);
          }
        }),
    };
    return s;
  }

  namespace {
    // TOML key is "name" but the field is displayName.
    const Schema<CalendarConfig::Account>& calendarAccountSchema() {
      static const Schema<CalendarConfig::Account> s = {
          field(&CalendarConfig::Account::type, "type"),
          field(&CalendarConfig::Account::displayName, "name"),
          field(&CalendarConfig::Account::color, "color"),
          field(&CalendarConfig::Account::provider, "provider"),
          field(&CalendarConfig::Account::serverUrl, "server_url"),
          field(&CalendarConfig::Account::username, "username"),
          field(&CalendarConfig::Account::calendars, "calendars"),
          custom<CalendarConfig::Account>(
              "credential_source",
              [](const toml::table& table, CalendarConfig::Account& out, std::string_view parentPath,
                 Diagnostics& diag) {
                const auto value = table["credential_source"].value<std::string>();
                if (!value.has_value()) {
                  warnWrongType(table, "credential_source", parentPath, diag, "a string");
                  return;
                }
                const std::string source = StringUtils::trim(*value);
                if (source == "secret-service") {
                  out.credentialSource = CalendarCredentialSource::SecretService;
                } else if (source == "file") {
                  out.credentialSource = CalendarCredentialSource::File;
                } else {
                  diag.error(
                      joinPath(parentPath, "credential_source"),
                      R"(credential_source must be "secret-service" or "file")"
                  );
                }
              },
              [](toml::table& table, const CalendarConfig::Account& in) {
                table.insert_or_assign(
                    "credential_source",
                    in.credentialSource == CalendarCredentialSource::File ? "file" : "secret-service"
                );
              }
          ),
          pathStringField(&CalendarConfig::Account::passwordFile, "password_file"),
          pathStringField(&CalendarConfig::Account::clientCertFile, "client_cert_file"),
          pathStringField(&CalendarConfig::Account::clientKeyFile, "client_key_file"),
          pathStringField(&CalendarConfig::Account::path, "path"),
          finalize<CalendarConfig::Account>([](CalendarConfig::Account& out, std::string_view parentPath,
                                               Diagnostics& diag) {
            if (out.type != "caldav") {
              if (!out.clientCertFile.empty()) {
                diag.error(joinPath(parentPath, "client_cert_file"), "client_cert_file is only valid for caldav");
              }
              if (!out.clientKeyFile.empty()) {
                diag.error(joinPath(parentPath, "client_key_file"), "client_key_file is only valid for caldav");
              }
            }
            if (out.type == "vdir") {
              if (out.credentialSource != CalendarCredentialSource::SecretService) {
                diag.error(joinPath(parentPath, "credential_source"), "credential_source is only valid for caldav");
              }
              if (!out.passwordFile.empty()) {
                diag.error(joinPath(parentPath, "password_file"), "password_file is only valid for caldav");
              }
              if (!out.username.empty()) {
                diag.error(joinPath(parentPath, "username"), "username is only valid for caldav");
              }
              if (!out.provider.empty()) {
                diag.error(joinPath(parentPath, "provider"), "provider is only valid for caldav");
              }
              if (!out.serverUrl.empty()) {
                diag.error(joinPath(parentPath, "server_url"), "server_url is not used for vdir accounts (use path)");
              }
              return;
            }
            if (out.type == "ics") {
              if (out.serverUrl.empty()) {
                diag.error(joinPath(parentPath, "server_url"), "ics accounts require server_url (.ics file URL)");
              }
              if (out.credentialSource != CalendarCredentialSource::SecretService) {
                diag.error(joinPath(parentPath, "credential_source"), "credential_source is only valid for caldav");
              }
              if (!out.passwordFile.empty()) {
                diag.error(joinPath(parentPath, "password_file"), "password_file is only valid for caldav");
              }
              if (!out.username.empty()) {
                diag.error(joinPath(parentPath, "username"), "username is only valid for caldav");
              }
              if (!out.provider.empty()) {
                diag.error(joinPath(parentPath, "provider"), "provider is only valid for caldav");
              }
              return;
            }
            if (out.type != "caldav") {
              if (out.credentialSource != CalendarCredentialSource::SecretService) {
                diag.error(joinPath(parentPath, "credential_source"), "credential_source is only valid for caldav");
              }
              if (!out.passwordFile.empty()) {
                diag.error(joinPath(parentPath, "password_file"), "password_file is only valid for caldav");
              }
              return;
            }
            if (out.credentialSource == CalendarCredentialSource::File) {
              if (out.passwordFile.empty()) {
                diag.error(
                    joinPath(parentPath, "password_file"),
                    R"(caldav accounts with credential_source = "file" require password_file)"
                );
              } else if (!std::filesystem::path(out.passwordFile).is_absolute()) {
                diag.error(joinPath(parentPath, "password_file"), "password_file must resolve to an absolute path");
              }
            } else if (!out.passwordFile.empty()) {
              diag.error(joinPath(parentPath, "password_file"), R"(password_file requires credential_source = "file")");
            }
            if (!out.clientCertFile.empty() || !out.clientKeyFile.empty()) {
              if (out.clientCertFile.empty()) {
                diag.error(joinPath(parentPath, "client_key_file"), "client_key_file without client_cert_file");
              } else if (!std::filesystem::path(out.clientCertFile).is_absolute()) {
                diag.error(
                    joinPath(parentPath, "client_cert_file"), "client_cert_file must resolve to an absolute path"
                );
              }
              if (out.clientKeyFile.empty()) {
                diag.error(joinPath(parentPath, "client_cert_file"), "client_cert_file without client_key_file");
              } else if (!std::filesystem::path(out.clientKeyFile).is_absolute()) {
                diag.error(joinPath(parentPath, "client_key_file"), "client_key_file must resolve to an absolute path");
              }
            }
            if (out.provider.empty()) {
              diag.error(
                  joinPath(parentPath, "provider"), R"(caldav accounts require provider = "icloud" or "custom")"
              );
              return;
            }
            if (out.provider == "icloud") {
              if (!out.serverUrl.empty()) {
                diag.error(joinPath(parentPath, "server_url"), "icloud accounts use the built-in CalDAV server URL");
              }
              return;
            }
            if (out.provider == "custom") {
              if (out.serverUrl.empty()) {
                diag.error(joinPath(parentPath, "server_url"), "custom caldav accounts require server_url");
              }
              return;
            }
            diag.error(joinPath(parentPath, "provider"), "unknown caldav provider \"" + out.provider + "\"");
          }),
      };
      return s;
    }
  } // namespace

  namespace {
    // optional<ColorSpec> stored as a config string. alwaysEmit writes
    // string-or-empty unconditionally (wallpaper.fill_color); otherwise only when
    // set (monitor overrides). A present non-string value is a hard error.
    template <typename Struct>
    Field<Struct> colorSpecField(
        std::optional<ColorSpec> Struct::* member, std::string_view key, bool alwaysEmit,
        std::optional<RowSpec> row = std::nullopt
    ) {
      return custom<Struct>(
          key,
          [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics&) {
            if (!tbl.contains(key)) {
              return;
            }
            auto v = tbl[key].value<std::string>();
            if (!v) {
              throw std::runtime_error(joinPath(parentPath, key) + ": expected string ColorSpec");
            }
            if (StringUtils::trim(*v).empty()) {
              out.*member = std::nullopt;
            } else {
              out.*member = colorSpecFromConfigString(*v, joinPath(parentPath, key));
            }
          },
          [member, key, alwaysEmit](toml::table& tbl, const Struct& in) {
            if ((in.*member).has_value()) {
              tbl.insert_or_assign(key, colorSpecToConfigString(*(in.*member)));
            } else if (alwaysEmit) {
              tbl.insert_or_assign(key, std::string{});
            }
          },
          std::move(row)
      );
    }

    template <typename Struct>
    Field<Struct> optionalBoolField(std::optional<bool> Struct::* member, std::string_view key) {
      return custom<Struct>(
          key,
          [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
            if (auto v = tbl[key].value<bool>()) {
              out.*member = v;
            } else {
              warnWrongType(tbl, key, parentPath, diag, "a boolean");
            }
          },
          [member, key](toml::table& tbl, const Struct& in) {
            if ((in.*member).has_value()) {
              tbl.insert_or_assign(key, *(in.*member));
            }
          }
      );
    }

    // vector<Enum> <-> array of enum keys; pushes fallback if the parsed list is empty.
    template <typename Struct, typename Enum, std::size_t N>
    Field<Struct> enumArrayField(
        std::vector<Enum> Struct::* member, std::string_view key, const EnumOption<Enum> (&options)[N],
        std::optional<Enum> fallbackIfEmpty
    ) {
      const EnumOption<Enum>* opts = options;
      return custom<Struct>(
          key,
          [member, key, opts,
           fallbackIfEmpty](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
            if (!tbl.contains(key)) {
              return;
            }
            const auto* arr = tbl[key].as_array();
            if (arr == nullptr) {
              diag.warn(joinPath(parentPath, key), "expected an array of strings");
              return;
            }
            (out.*member).clear();
            std::size_t index = 0;
            for (const auto& item : *arr) {
              if (auto s = item.value<std::string>()) {
                const std::string trimmed = StringUtils::trim(*s);
                if (auto e = enumLookup(opts, N, trimmed)) {
                  (out.*member).push_back(*e);
                } else {
                  diag.warn(
                      joinPath(parentPath, key) + '[' + std::to_string(index) + ']', "unknown value \"" + *s + "\""
                  );
                }
              } else {
                diag.warn(joinPath(parentPath, key) + '[' + std::to_string(index) + ']', "expected a string");
              }
              ++index;
            }
            if ((out.*member).empty() && fallbackIfEmpty) {
              (out.*member).push_back(*fallbackIfEmpty);
            }
          },
          [member, key, opts](toml::table& tbl, const Struct& in) {
            toml::array arr;
            for (auto e : in.*member) {
              const std::string_view k = enumKeyOf(opts, N, e);
              if (!k.empty()) {
                arr.push_back(std::string(k));
              }
            }
            tbl.insert_or_assign(key, std::move(arr));
          }
      );
    }

    const Schema<WallpaperAutomationConfig>& wallpaperAutomationSchema() {
      static const Schema<WallpaperAutomationConfig> s = {
          field(
              &WallpaperAutomationConfig::enabled, "enabled",
              RowSpec{
                  .section = "wallpaper",
                  .group = "automation",
                  .label = "wallpaper.automation",
                  .tags = "rotate slideshow",
              }
          ),
          field(&WallpaperAutomationConfig::intervalSeconds, "interval_seconds", kWallpaperAutomationIntervalRange),
          // order accepts case-insensitive random|alphabetical|time-of-day.
          custom<WallpaperAutomationConfig>(
              "order",
              [](const toml::table& tbl, WallpaperAutomationConfig& out, std::string_view parentPath,
                 Diagnostics& diag) {
                if (auto v = tbl["order"].value<std::string>()) {
                  const std::string lowered = StringUtils::toLower(StringUtils::trim(*v));
                  if (auto parsed = enumFromKey(kWallpaperAutomationOrders, lowered)) {
                    out.order = *parsed;
                  } else {
                    diag.warn(
                        joinPath(parentPath, "order"), "expected random|alphabetical|time-of-day, got \"" + *v + "\""
                    );
                  }
                } else {
                  warnWrongType(
                      tbl, "order", parentPath, diag,
                      enumKeyList(kWallpaperAutomationOrders, std::size(kWallpaperAutomationOrders))
                  );
                }
              },
              [](toml::table& tbl, const WallpaperAutomationConfig& in) {
                tbl.insert_or_assign("order", std::string(enumToKey(kWallpaperAutomationOrders, in.order)));
              },
              RowSpec{
                  .kind = RowSpec::Kind::Select,
                  .section = "wallpaper",
                  .group = "automation",
                  .label = "wallpaper.automation-order",
                  .tags = "rotate slideshow",
                  .segmented = true,
                  .choices = enumChoices(kWallpaperAutomationOrders),
              }
          ),
          pathStringField(&WallpaperAutomationConfig::morning, "morning"),
          pathStringField(&WallpaperAutomationConfig::day, "day"),
          pathStringField(&WallpaperAutomationConfig::evening, "evening"),
          pathStringField(&WallpaperAutomationConfig::night, "night"),
      };
      return s;
    }

    const Schema<WallpaperMonitorOverride>& wallpaperMonitorSchema() {
      static const Schema<WallpaperMonitorOverride> s = {
          field(&WallpaperMonitorOverride::match, "match"),
          optionalBoolField(&WallpaperMonitorOverride::enabled, "enabled"),
          colorSpecField(&WallpaperMonitorOverride::fillColor, "fill_color", /*alwaysEmit=*/false),
          optionalPathStringField(&WallpaperMonitorOverride::directory, "directory"),
          optionalPathStringField(&WallpaperMonitorOverride::directoryLight, "directory_light"),
          optionalPathStringField(&WallpaperMonitorOverride::directoryDark, "directory_dark"),
      };
      return s;
    }
  } // namespace

  const Schema<WallpaperAutomationConfig>& wallpaperAutomationRowsSchema() { return wallpaperAutomationSchema(); }

  namespace {
    const Schema<IdleBehaviorConfig>& idleBehaviorSchema() {
      static const Schema<IdleBehaviorConfig> s = {
          field(&IdleBehaviorConfig::enabled, "enabled"),
          field(&IdleBehaviorConfig::timeoutSeconds, "timeout"),
          field(&IdleBehaviorConfig::lockedTimeoutSeconds, "locked_timeout"),
          field(&IdleBehaviorConfig::power, "power"),
          // action is trimmed on read.
          custom<IdleBehaviorConfig>(
              "action",
              [](const toml::table& tbl, IdleBehaviorConfig& out, std::string_view parentPath, Diagnostics& diag) {
                if (auto v = tbl["action"].value<std::string>()) {
                  out.action = StringUtils::trim(*v);
                } else {
                  warnWrongType(tbl, "action", parentPath, diag, "a string");
                }
              },
              [](toml::table& tbl, const IdleBehaviorConfig& in) { tbl.insert_or_assign("action", in.action); }
          ),
          field(&IdleBehaviorConfig::command, "command"),
          field(&IdleBehaviorConfig::resumeCommand, "resume_command"),
          // Emitted only for a bare `suspend` that opts out of pre-suspend locking.
          custom<IdleBehaviorConfig>(
              "lock_before_suspend",
              [](const toml::table& tbl, IdleBehaviorConfig& out, std::string_view parentPath, Diagnostics& diag) {
                if (auto v = tbl["lock_before_suspend"].value<bool>()) {
                  out.lockBeforeSuspend = *v;
                } else {
                  warnWrongType(tbl, "lock_before_suspend", parentPath, diag, "a boolean");
                }
              },
              [](toml::table& tbl, const IdleBehaviorConfig& in) {
                if (in.action == "suspend" && !in.lockBeforeSuspend) {
                  tbl.insert_or_assign("lock_before_suspend", false);
                }
              }
          ),
          finalize<IdleBehaviorConfig>([](IdleBehaviorConfig& b, std::string_view, Diagnostics&) {
            normalizeIdleBehaviorAction(b);
          }),
      };
      return s;
    }
  } // namespace

  const Schema<IdleConfig>& idleSchema() {
    static const Schema<IdleConfig> s = {
        field(
            &IdleConfig::onLeave, "on_leave",
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "power",
                .group = "idle",
                .label = "idle.on-leave",
                .tags = "presence sensor away walk leave lock dim",
                .segmented = true,
                .choices = {{"off", "settings.options.idle.on-leave.off"},
                            {"dim", "settings.options.idle.on-leave.dim"},
                            {"lock", "settings.options.idle.on-leave.lock"}},
                .hideWithout = RowSpec::Needs::PresenceSensor,
            }
        ),
        field(
            &IdleConfig::leaveDelaySeconds, "leave_delay_seconds", Range<std::int64_t>{5, 600},
            RowSpec{
                .kind = RowSpec::Kind::Stepper,
                .section = "power",
                .group = "idle",
                .label = "idle.leave-delay",
                .tags = "presence sensor away leave lock seconds",
                .range = {5.0, 300.0, 5.0},
                .hideWithout = RowSpec::Needs::PresenceSensor,
            }
        ),
        field(
            &IdleConfig::wakeOnApproach, "wake_on_approach",
            RowSpec{
                .section = "power",
                .group = "idle",
                .label = "idle.wake-on-approach",
                .tags = "presence sensor approach return wake screen",
                .hideWithout = RowSpec::Needs::PresenceSensor,
            }
        ),
        field(&IdleConfig::keepAwakeOnLid, "keep_awake_on_lid"),
        // behavior_order is emitted here (vector order); the actual reorder runs
        // last, after the behavior map has been read.
        custom<IdleConfig>(
            "behavior_order", [](const toml::table&, IdleConfig&, std::string_view, Diagnostics&) {},
            [](toml::table& tbl, const IdleConfig& in) {
              toml::array order;
              for (const auto& b : in.behaviors) {
                if (!b.name.empty()) {
                  order.push_back(b.name);
                }
              }
              tbl.insert_or_assign("behavior_order", std::move(order));
            }
        ),
        namedMap<IdleConfig, IdleBehaviorConfig>(
            &IdleConfig::behaviors, "behavior", idleBehaviorSchema(),
            [](IdleBehaviorConfig& b, std::string_view name) { b.name = std::string(name); },
            [](const IdleBehaviorConfig& b) { return b.name; }
        ),
        // Keyless finalizer: reorder behaviors to match behavior_order, leaving
        // any unlisted behaviors in their original relative order at the end.
        custom<IdleConfig>(
            "",
            [](const toml::table& tbl, IdleConfig& out, std::string_view parentPath, Diagnostics& diag) {
              const auto* orderArr = tbl["behavior_order"].as_array();
              if (orderArr == nullptr) {
                warnWrongType(tbl, "behavior_order", parentPath, diag, "an array of strings");
              }
              if (orderArr == nullptr || out.behaviors.empty()) {
                return;
              }
              std::vector<std::string> orderedNames;
              for (auto& name : readStringArray(*orderArr, joinPath(parentPath, "behavior_order"), diag)) {
                if (!name.empty()) {
                  orderedNames.push_back(std::move(name));
                }
              }
              if (orderedNames.empty()) {
                return;
              }
              std::unordered_map<std::string, IdleBehaviorConfig> byName;
              for (auto& b : out.behaviors) {
                byName.insert_or_assign(b.name, std::move(b));
              }
              std::vector<IdleBehaviorConfig> ordered;
              ordered.reserve(byName.size());
              for (const auto& name : orderedNames) {
                auto it = byName.find(name);
                if (it == byName.end()) {
                  continue;
                }
                ordered.push_back(std::move(it->second));
                byName.erase(it);
              }
              for (auto& [name, b] : byName) {
                (void)name;
                ordered.push_back(std::move(b));
              }
              out.behaviors = std::move(ordered);
            },
            [](toml::table&, const IdleConfig&) {}
        ),
    };
    return s;
  }

  const Schema<ThemeConfig>& themeSchema() {
    static const Schema<ThemeConfig> s = {
        // Retired keys (one token palette, no app templates): read and dropped so old configs load without a warning.
        retiredField<ThemeConfig>("source"),
        retiredField<ThemeConfig>("builtin"),
        retiredField<ThemeConfig>("community_palette"),
        retiredField<ThemeConfig>("custom_palette"),
        retiredField<ThemeConfig>("wallpaper_scheme"),
        retiredField<ThemeConfig>("templates"),
        enumField(
            &ThemeConfig::mode, "mode", kThemeModes,
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "appearance",
                .group = "theme",
                .label = "appearance.theme-mode",
                .tags = "dark light auto colors",
                .segmented = true,
            }
        ),
        enumField(
            &ThemeConfig::shellMode, "shell_mode", kShellThemeModes,
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "appearance",
                .group = "theme",
                .label = "appearance.shell-theme-mode",
                .tags = "dark light auto follow shell apps templates colors",
                .segmented = true,
            }
        ),
        field(
            &ThemeConfig::pureBlackDark, "pure_black_dark",
            RowSpec{.section = "appearance", .group = "theme", .tags = "oled amoled true black background contrast"}
        ),
        field(
            &ThemeConfig::toolkitThemes, "toolkit_themes",
            RowSpec{
                .section = "appearance",
                .group = "theme",
                .tags = "gtk qt kde fcitx5 libadwaita apps colors accent theme",
            }
        ),
        enumField(&ThemeConfig::accentSource, "accent_source", kAccentSources),
        field(&ThemeConfig::desktopTheme, "desktop_theme"),
    };
    return s;
  }

  namespace {
    // Plain string, but emitted only when non-empty (shell.lang).
    template <typename Struct>
    Field<Struct>
    stringIfNonEmptyField(std::string Struct::* member, std::string_view key, std::optional<RowSpec> row = std::nullopt) {
      return custom<Struct>(
          key,
          [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
            if (auto v = tbl[key].value<std::string>()) {
              out.*member = *v;
            } else {
              warnWrongType(tbl, key, parentPath, diag, "a string");
            }
          },
          [member, key](toml::table& tbl, const Struct& in) {
            if (!(in.*member).empty()) {
              tbl.insert_or_assign(key, in.*member);
            }
          },
          std::move(row)
      );
    }

    const Schema<ShellConfig::ShadowConfig>& shellShadowSchema() {
      static const Schema<ShellConfig::ShadowConfig> s = {
          field(
              &ShellConfig::ShadowConfig::alpha, "alpha", kUnitRange,
              RowSpec{
                  .kind = RowSpec::Kind::Slider,
                  .section = "appearance",
                  .group = "surfaces",
                  .label = "appearance.global-shadow-alpha",
                  .title = "shared.shadow-alpha",
                  .tags = "shadow opacity",
              }
          ),
      };
      return s;
    }

    // Optional strings stored trimmed-or-nullopt, always emitted (value_or("")).
    Field<DmenuEntryConfig>
    dmenuOptionalString(std::optional<std::string> DmenuEntryConfig::* member, std::string_view key) {
      return custom<DmenuEntryConfig>(
          key,
          [member, key](const toml::table& tbl, DmenuEntryConfig& out, std::string_view parentPath, Diagnostics& diag) {
            if (auto v = tbl[key].value<std::string>()) {
              const std::string trimmed = StringUtils::trim(*v);
              out.*member = trimmed.empty() ? std::optional<std::string>{} : std::optional<std::string>{trimmed};
            } else {
              warnWrongType(tbl, key, parentPath, diag, "a string");
            }
          },
          [member, key](toml::table& tbl, const DmenuEntryConfig& in) {
            tbl.insert_or_assign(key, (in.*member).value_or(""));
          }
      );
    }

    const Schema<DmenuEntryConfig>& dmenuEntrySchema() {
      static const Schema<DmenuEntryConfig> s = {
          field(&DmenuEntryConfig::command, "command"),
          dmenuOptionalString(&DmenuEntryConfig::exec, "exec"),
          dmenuOptionalString(&DmenuEntryConfig::prefix, "prefix"),
          dmenuOptionalString(&DmenuEntryConfig::label, "label"),
          dmenuOptionalString(&DmenuEntryConfig::glyph, "glyph"),
          field(&DmenuEntryConfig::global, "global"),
          field(&DmenuEntryConfig::freeform, "freeform"),
      };
      return s;
    }

    const Schema<ShellConfig::LauncherConfig::DmenuConfig>& shellLauncherDmenuSchema() {
      static const Schema<ShellConfig::LauncherConfig::DmenuConfig> s = {
          namedMap<ShellConfig::LauncherConfig::DmenuConfig, DmenuEntryConfig>(
              &ShellConfig::LauncherConfig::DmenuConfig::entries, "entry", dmenuEntrySchema(),
              [](DmenuEntryConfig& e, std::string_view name) { e.id = std::string(name); },
              [](const DmenuEntryConfig& e) { return e.id; }
          ),
      };
      return s;
    }

    const Schema<ShellConfig::PanelConfig>& shellPanelSchema() {
      static const Schema<ShellConfig::PanelConfig> s = {
          retiredField<ShellConfig::PanelConfig>("session_placement"),
          retiredField<ShellConfig::PanelConfig>("session_position"),
          retiredField<ShellConfig::PanelConfig>("transparency_mode"),
          enumField(&ShellConfig::PanelConfig::controlCenterPlacement, "control_center_placement", kPanelPlacements),
          field(&ShellConfig::PanelConfig::launcherPosition, "launcher_position"),
          field(&ShellConfig::PanelConfig::floatingOffset, "floating_offset", Range<std::int64_t>{0, 100}),
          field(&ShellConfig::PanelConfig::openNearClickControlCenter, "open_near_click_control_center"),
      };
      return s;
    }

    const Schema<LauncherProviderConfig>& launcherProviderSchema() {
      static const Schema<LauncherProviderConfig> s = {
          field(&LauncherProviderConfig::prefix, "prefix"),
          optionalBoolField(&LauncherProviderConfig::global, "global"),
      };
      return s;
    }

    const Schema<ShellConfig::LauncherConfig>& shellLauncherSchema() {
      const auto launcherToggle = [](std::string_view label, std::string_view tags) {
        return RowSpec{.section = "launcher", .group = "launcher", .label = label, .tags = tags};
      };
      static const Schema<ShellConfig::LauncherConfig> s = {
          enumField(
              &ShellConfig::LauncherConfig::layout, "layout", ShellConfig::kLauncherLayouts,
              RowSpec{
                  .kind = RowSpec::Kind::Select,
                  .section = "launcher",
                  .group = "launcher",
                  .label = "panels.launcher-layout",
                  .tags = "launcher layout simple full classic minimal compact toolbar tabs",
                  .segmented = true,
              }
          ),
          field(
              &ShellConfig::LauncherConfig::width, "width", noctalia::config::schema::kLauncherWidthRange,
              RowSpec{
                  .kind = RowSpec::Kind::Slider,
                  .section = "launcher",
                  .group = "launcher",
                  .label = "panels.launcher-width",
                  .tags = "launcher panel width size",
                  .suffix = "px",
              }
          ),
          retiredField<ShellConfig::LauncherConfig>("search_position"),
          enumField(
              &ShellConfig::LauncherConfig::defaultView, "default_view", ShellConfig::kLauncherDefaultViews,
              RowSpec{
                  .kind = RowSpec::Kind::Select,
                  .section = "launcher",
                  .group = "launcher",
                  .label = "panels.launcher-default-view",
                  .tags = "launcher default view recent pinned all apps categories",
              }
          ),
          enumField(
              &ShellConfig::LauncherConfig::startView, "start_view", ShellConfig::kLauncherStartViews,
              RowSpec{
                  .kind = RowSpec::Kind::Select,
                  .section = "launcher",
                  .group = "launcher",
                  .label = "panels.launcher-start-view",
                  .tags = "launcher start all apps view category grid list",
              }
          ),
          field(
              &ShellConfig::LauncherConfig::categories, "categories",
              launcherToggle("panels.launcher-categories", "launcher categories chips filter recent all")
          ),
          field(
              &ShellConfig::LauncherConfig::categoryIconsOnly, "category_icons_only",
              launcherToggle("panels.launcher-category-icons-only", "launcher app category icons labels text")
          ),
          retiredField<ShellConfig::LauncherConfig>("show_settings_button"),
          field(
              &ShellConfig::LauncherConfig::showIcons, "show_icons",
              RowSpec{
                  .section = "launcher",
                  .group = "display",
                  .label = "panels.launcher-show-icons",
                  .tags = "launcher app icons hide",
              }
          ),
          field(
              &ShellConfig::LauncherConfig::appGrid, "app_grid",
              RowSpec{
                  .section = "launcher",
                  .group = "display",
                  .label = "panels.launcher-grid",
                  .tags = "launcher grid icons view layout",
              }
          ),
          field(
              &ShellConfig::LauncherConfig::trackUsage, "track_usage",
              RowSpec{
                  .section = "launcher",
                  .group = "history",
                  .label = "panels.launcher-track-usage",
                  .tags = "launcher track usage recent history frequency privacy",
              }
          ),
          field(
              &ShellConfig::LauncherConfig::sortByUsage, "sort_by_usage",
              RowSpec{
                  .section = "launcher",
                  .group = "history",
                  .label = "panels.launcher-sort-by-usage",
                  .tags = "launcher sort usage recently used frequency",
              }
          ),
          field(
              &ShellConfig::LauncherConfig::pinned, "pinned",
              RowSpec{
                  .kind = RowSpec::Kind::List,
                  .section = "launcher",
                  .group = "pinned-apps",
                  .label = "panels.launcher-pinned-apps",
                  .tags = "launcher pinned apps",
              }
          ),
          field(&ShellConfig::LauncherConfig::nicknames, "nicknames"),
          field(&ShellConfig::LauncherConfig::favorites, "favorites"),
          field(&ShellConfig::LauncherConfig::quicklinks, "quicklinks"),
          enumField(
              &ShellConfig::LauncherConfig::emojiSkinTone, "emoji_skin_tone", kEmojiSkinTones,
              RowSpec{
                  .kind = RowSpec::Kind::Select,
                  .section = "launcher",
                  .group = "behavior",
                  .label = "panels.launcher-emoji-skin-tone",
                  .tags = "launcher emoji skin tone default",
              }
          ),
          subTable(&ShellConfig::LauncherConfig::dmenu, "dmenu", shellLauncherDmenuSchema()),
          namedMap<ShellConfig::LauncherConfig, LauncherProviderConfig>(
              &ShellConfig::LauncherConfig::providers, "providers", launcherProviderSchema(),
              [](LauncherProviderConfig& elem, std::string_view name) { elem.name = StringUtils::toLower(name); },
              [](const LauncherProviderConfig& elem) { return elem.name; }
          ),
      };
      return s;
    }

    const Schema<ShellConfig::ShelfConfig>& shellShelfSchema() {
      static const Schema<ShellConfig::ShelfConfig> s = {
          enumField(
              &ShellConfig::ShelfConfig::design, "design", ShellConfig::kShelfDesigns,
              RowSpec{
                  .kind = RowSpec::Kind::Select,
                  .section = "dock",
                  .group = "shelf",
                  .label = "shell.shelf-design",
                  .tags = "shelf files look style design glass boards books covers classic old list tabs",
                  .segmented = true,
              }
          ),
      };
      return s;
    }

    const Schema<ShellConfig::WindowSwitcherConfig>& shellWindowSwitcherSchema() {
      static const Schema<ShellConfig::WindowSwitcherConfig> s = {
          enumField(
              &ShellConfig::WindowSwitcherConfig::style, "style", ShellConfig::kWindowSwitcherStyles,
              RowSpec{
                  .kind = RowSpec::Kind::Select,
                  .section = "windows",
                  .group = "window-switcher",
                  .label = "shell.window-switcher-style",
                  .tags = "window switcher alt tab style carousel compact",
              }
          ),
          field(
              &ShellConfig::WindowSwitcherConfig::mru, "mru",
              RowSpec{
                  .section = "windows",
                  .group = "window-switcher",
                  .label = "shell.window-switcher-mru",
                  .tags = "window switcher alt tab mru most recently used",
              }
          ),
          field(
              &ShellConfig::WindowSwitcherConfig::showAllOutputs, "show_all_outputs",
              RowSpec{
                  .section = "windows",
                  .group = "window-switcher",
                  .label = "shell.window-switcher-show-all-outputs",
                  .tags = "window switcher alt tab monitor display output screen all current",
              }
          ),
          field(
              &ShellConfig::WindowSwitcherConfig::currentWorkspaceOnly, "current_workspace_only",
              RowSpec{
                  .section = "windows",
                  .group = "window-switcher",
                  .label = "shell.window-switcher-current-workspace-only",
                  .tags = "window switcher alt tab workspace current only filter",
              }
          ),
      };
      return s;
    }

    const Schema<ShellConfig::MprisConfig>& shellMprisSchema() {
      static const Schema<ShellConfig::MprisConfig> s = {
          field(&ShellConfig::MprisConfig::blacklist, "blacklist"),
      };
      return s;
    }

    const Schema<ShellConfig::PictureTextConfig>& shellPictureTextSchema() {
      static const Schema<ShellConfig::PictureTextConfig> s = {
          field(&ShellConfig::PictureTextConfig::keepLineBreaks, "keep_line_breaks"),
          field(&ShellConfig::PictureTextConfig::selectInViewer, "select_in_viewer"),
      };
      return s;
    }

    // NOTE: the serializer previously never emitted [shell.screenshot] (read-only gap);
    // including it here fixes the export, mirroring the calendar gap-fix.
    const Schema<ShellConfig::ScreenshotConfig>& shellScreenshotSchema() {
      static const Schema<ShellConfig::ScreenshotConfig> s = {
          field(
              &ShellConfig::ScreenshotConfig::saveToFile, "save_to_file",
              RowSpec{
                  .section = "screenshot",
                  .group = "screenshot-output",
                  .label = "shell.screenshot-save-to-file",
                  .tags = "screenshot capture save file",
              }
          ),
          field(
              &ShellConfig::ScreenshotConfig::copyToClipboard, "copy_to_clipboard",
              RowSpec{
                  .section = "screenshot",
                  .group = "screenshot-output",
                  .label = "shell.screenshot-copy-to-clipboard",
                  .tags = "screenshot capture clipboard copy",
              }
          ),
          retiredField<ShellConfig::ScreenshotConfig>("freeze_screen"),
          field(
              &ShellConfig::ScreenshotConfig::rememberLastRegion, "remember_last_region",
              RowSpec{
                  .section = "screenshot",
                  .group = "screenshot-capture",
                  .label = "shell.screenshot-remember-last-region",
                  .tags = "screenshot capture remember last region selection",
              }
          ),
          field(
              &ShellConfig::ScreenshotConfig::showCursor, "show_cursor",
              RowSpec{
                  .section = "screenshot",
                  .group = "screenshot-capture",
                  .label = "shell.screenshot-show-cursor",
                  .tags = "screenshot capture show cursor pointer mouse",
              }
          ),
          enumField(
              &ShellConfig::ScreenshotConfig::timer, "timer", kScreenshotTimers,
              RowSpec{
                  .kind = RowSpec::Kind::Select,
                  .section = "screenshot",
                  .group = "screenshot-capture",
                  .label = "shell.screenshot-timer",
                  .tags = "screenshot capture timer delay countdown wait",
              }
          ),
          field(
              &ShellConfig::ScreenshotConfig::annotate, "annotate",
              RowSpec{
                  .section = "screenshot",
                  .group = "screenshot-annotation",
                  .label = "shell.screenshot-annotate",
                  .tags = "screenshot annotate annotation draw edit markup",
              }
          ),
          field(
              &ShellConfig::ScreenshotConfig::showPreview, "show_preview",
              RowSpec{
                  .section = "screenshot",
                  .group = "screenshot-annotation",
                  .label = "shell.screenshot-show-preview",
                  .tags = "screenshot preview card thumbnail drag pin after",
              }
          ),
          field(
              &ShellConfig::ScreenshotConfig::pipeToCommand, "pipe_to_command",
              RowSpec{
                  .section = "screenshot",
                  .group = "screenshot-output",
                  .label = "shell.screenshot-pipe-to-command",
                  .tags = "screenshot capture run pipe command stdin",
              }
          ),
          field(
              &ShellConfig::ScreenshotConfig::pipeCommand, "pipe_command",
              RowSpec{
                  .kind = RowSpec::Kind::Text,
                  .section = "screenshot",
                  .group = "screenshot-output",
                  .label = "shell.screenshot-pipe-command",
                  .tags = "screenshot capture run pipe command stdin png",
                  .placeholderKey = "settings.schema.shell.screenshot-pipe-command.placeholder",
                  .width = 320.0F,
              }
          ),
          field(
              &ShellConfig::ScreenshotConfig::directory, "directory",
              RowSpec{
                  .kind = RowSpec::Kind::Text,
                  .section = "screenshot",
                  .group = "screenshot-output",
                  .label = "shell.screenshot-directory",
                  .tags = "screenshot capture directory folder save location",
                  .placeholderKey = "settings.schema.shell.screenshot-directory.placeholder",
                  .browse = RowSpec::Browse::Folder,
              }
          ),
          field(
              &ShellConfig::ScreenshotConfig::filenamePattern, "filename_pattern",
              RowSpec{
                  .kind = RowSpec::Kind::Text,
                  .section = "screenshot",
                  .group = "screenshot-output",
                  .label = "shell.screenshot-filename-pattern",
                  .tags = "screenshot capture filename pattern strftime",
                  .placeholder = "screenshot_%Y%m%d_%H%M%S",
                  .width = 280.0F,
              }
          ),
          field(
              &ShellConfig::ScreenshotConfig::appendModeSuffix, "append_mode_suffix",
              RowSpec{
                  .section = "screenshot",
                  .group = "screenshot-output",
                  .label = "shell.screenshot-append-mode-suffix",
                  .tags = "screenshot filename suffix mode region window",
              }
          ),
          enumField(
              &ShellConfig::ScreenshotConfig::format, "format", kScreenshotFormats,
              RowSpec{
                  .kind = RowSpec::Kind::Select,
                  .section = "screenshot",
                  .group = "screenshot-output",
                  .label = "shell.screenshot-format",
                  .tags = "screenshot capture save file format png jpeg jpg webp jxl jpeg-xl",
              }
          ),
      };
      return s;
    }

    // command/label/glyph are stored trimmed-or-nullopt but always emitted (value_or("")).
    Field<SessionPanelActionConfig>
    sessionOptionalString(std::optional<std::string> SessionPanelActionConfig::* member, std::string_view key) {
      return custom<SessionPanelActionConfig>(
          key,
          [member,
           key](const toml::table& tbl, SessionPanelActionConfig& out, std::string_view parentPath, Diagnostics& diag) {
            if (auto v = tbl[key].value<std::string>()) {
              const std::string trimmed = StringUtils::trim(*v);
              out.*member = trimmed.empty() ? std::optional<std::string>{} : std::optional<std::string>{trimmed};
            } else {
              warnWrongType(tbl, key, parentPath, diag, "a string");
            }
          },
          [member, key](toml::table& tbl, const SessionPanelActionConfig& in) {
            tbl.insert_or_assign(key, (in.*member).value_or(""));
          }
      );
    }

    const Schema<SessionPanelActionConfig>& sessionActionSchema() {
      static const Schema<SessionPanelActionConfig> s = {
          custom<SessionPanelActionConfig>(
              "action",
              [](const toml::table& tbl, SessionPanelActionConfig& out, std::string_view parentPath,
                 Diagnostics& diag) {
                if (auto v = tbl["action"].value<std::string>()) {
                  out.action = StringUtils::toLower(StringUtils::trim(*v));
                } else {
                  warnWrongType(tbl, "action", parentPath, diag, "a string");
                }
              },
              [](toml::table& tbl, const SessionPanelActionConfig& in) { tbl.insert_or_assign("action", in.action); }
          ),
          field(&SessionPanelActionConfig::enabled, "enabled"),
          sessionOptionalString(&SessionPanelActionConfig::command, "command"),
          sessionOptionalString(&SessionPanelActionConfig::label, "label"),
          sessionOptionalString(&SessionPanelActionConfig::glyph, "glyph"),
          enumField(&SessionPanelActionConfig::variant, "variant", kSessionActionButtonVariants),
          custom<SessionPanelActionConfig>(
              "shortcut",
              [](const toml::table& tbl, SessionPanelActionConfig& out, std::string_view parentPath,
                 Diagnostics& diag) {
                if (auto v = tbl["shortcut"].value<std::string>()) {
                  const std::string spec = StringUtils::trim(*v);
                  if (!spec.empty()) {
                    out.shortcut = parseKeyChordSpec(spec);
                  }
                } else {
                  warnWrongType(tbl, "shortcut", parentPath, diag, "a string");
                }
              },
              [](toml::table& tbl, const SessionPanelActionConfig& in) {
                tbl.insert_or_assign(
                    "shortcut", in.shortcut.has_value() ? keyChordToString(*in.shortcut) : std::string{}
                );
              }
          ),
          custom<SessionPanelActionConfig>(
              "lockscreen_shortcut",
              [](const toml::table& tbl, SessionPanelActionConfig& out, std::string_view parentPath,
                 Diagnostics& diag) {
                if (auto v = tbl["lockscreen_shortcut"].value<std::string>()) {
                  const std::string spec = StringUtils::trim(*v);
                  if (spec.empty()) {
                    return;
                  }
                  auto chord = parseKeyChordSpec(spec);
                  if (chord.has_value() && isTextKeyChord(*chord)) {
                    diag.warn(
                        joinPath(parentPath, "lockscreen_shortcut"),
                        "\""
                            + spec
                            + "\" types text into the password field; use a non-printable key or a Ctrl/Alt chord"
                    );
                    return;
                  }
                  out.lockscreenShortcut = chord;
                } else {
                  warnWrongType(tbl, "lockscreen_shortcut", parentPath, diag, "a string");
                }
              },
              [](toml::table& tbl, const SessionPanelActionConfig& in) {
                tbl.insert_or_assign(
                    "lockscreen_shortcut",
                    in.lockscreenShortcut.has_value() ? keyChordToString(*in.lockscreenShortcut) : std::string{}
                );
              }
          ),
          retiredField<SessionPanelActionConfig>("countdown_seconds"),
      };
      return s;
    }

    const Schema<ShellSessionConfig::ShellSessionPowerConfig>& shellSessionPowerSchema();

    const Schema<ShellGreeterSyncConfig>& shellGreeterSyncSchema() {
      static const Schema<ShellGreeterSyncConfig> s = {
          field(&ShellGreeterSyncConfig::autoSync, "auto_sync"),
          custom<ShellGreeterSyncConfig>(
              "privilege_command",
              [](const toml::table& tbl, ShellGreeterSyncConfig& out, std::string_view parentPath, Diagnostics& diag) {
                if (auto v = tbl["privilege_command"].value<std::string>()) {
                  out.privilegeCommand = StringUtils::trim(*v);
                } else {
                  warnWrongType(tbl, "privilege_command", parentPath, diag, "a string");
                }
              },
              [](toml::table& tbl, const ShellGreeterSyncConfig& in) {
                if (!in.privilegeCommand.empty()) {
                  tbl.insert_or_assign("privilege_command", in.privilegeCommand);
                }
              }
          ),
      };
      return s;
    }

    const Schema<ShellSessionConfig>& shellSessionSchema() {
      static const Schema<ShellSessionConfig> s = {
          retiredField<ShellSessionConfig>("grid"),
          arrayOf<ShellSessionConfig, SessionPanelActionConfig>(
              &ShellSessionConfig::actions, "actions", sessionActionSchema(),
              [](const SessionPanelActionConfig& a) { return !a.action.empty(); }
          ),
          subTable(&ShellSessionConfig::power, "power", shellSessionPowerSchema()),
      };
      return s;
    }
  } // namespace

  const Schema<ShellConfig::ShadowConfig>& shellShadowRowsSchema() { return shellShadowSchema(); }

  const Schema<ShellConfig::ScreenshotConfig>& screenshotSchema() { return shellScreenshotSchema(); }
  const Schema<ShellConfig::LauncherConfig>& launcherSchema() { return shellLauncherSchema(); }
  const Schema<ShellConfig::PanelConfig>& panelSchema() { return shellPanelSchema(); }
  const Schema<ShellConfig::WindowSwitcherConfig>& windowSwitcherSchema() { return shellWindowSwitcherSchema(); }
  const Schema<ShellConfig::ShelfConfig>& shelfSchema() { return shellShelfSchema(); }
  const Schema<ShellSessionConfig>& sessionSchema() { return shellSessionSchema(); }
  const Schema<ControlCenterConfig::CalendarTabConfig>& calendarTabRowsSchema() { return calendarTabSchema(); }

  const Schema<ShellConfig>& shellSchema() {
    static const Schema<ShellConfig> s = {
        field(
            &ShellConfig::cornerRadiusScale, "corner_radius_scale", kCornerRadiusScaleRange,
            RowSpec{
                .kind = RowSpec::Kind::Slider,
                .section = "appearance",
                .group = "surfaces",
                .label = "appearance.corner-roundness",
                .tags = "rounded corners radius",
            }
        ),
        field(
            &ShellConfig::borders, "borders",
            RowSpec{
                .section = "appearance",
                .group = "window-borders",
                .label = "appearance.borders",
                .tags = "button card input text box field popup menu dropdown osd outline border flat minimal",
            }
        ),
        stringIfNonEmptyField(
            &ShellConfig::lang, "lang",
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "text-scale",
                .group = "text",
                .label = "appearance.language",
                .tags = "locale translation",
                .options = RowSpec::Options::Languages,
            }
        ),
        field(
            &ShellConfig::timeFormat, "time_format",
            RowSpec{
                .kind = RowSpec::Kind::Text,
                .section = "shell",
                .group = "general",
                .tags = "clock time format strftime chrono",
                .placeholder = "{:%H:%M}",
            }
        ),
        field(
            &ShellConfig::dateFormat, "date_format",
            RowSpec{
                .kind = RowSpec::Kind::Text,
                .section = "shell",
                .group = "general",
                .tags = "calendar date format strftime chrono",
                .placeholder = "%A, %x",
            }
        ),
        field(
            &ShellConfig::offlineMode, "offline_mode",
            RowSpec{
                .section = "security",
                .group = "network",
                .label = "shell.offline-mode",
                .tags = "network http fetch download",
            }
        ),
        stringIfNonEmptyField(&ShellConfig::panelAnchorBar, "panel_anchor_bar"),
        // Retired keys (no upstream server calls): read and dropped so old configs load without a warning.
        retiredField<ShellConfig>("external_ip_enabled"),
        retiredField<ShellConfig>("telemetry_enabled"),
        field(&ShellConfig::setupWizardEnabled, "setup_wizard_enabled"),
        // Retired keys (Andromeda only): read and dropped so old configs load without a warning.
        retiredField<ShellConfig>("settings_show_advanced"),
        retiredField<ShellConfig>("umbriel_overview_type_to_launch_enabled"),
        retiredField<ShellConfig>("niri_overview_type_to_launch_enabled"),
        retiredField<ShellConfig>("niri_overview_close_on_launch_enabled"),
        retiredField<ShellConfig>("andromeda_overview_type_to_launch_enabled"),
        field(
            &ShellConfig::andromedaAudioProviderEnabled, "andromeda_audio_provider_enabled",
            RowSpec{
                .section = "services",
                .group = "audio",
                .label = "shell.andromeda-audio-provider",
                .tags = "andromeda audio spectrum shader effects provider",
            }
        ),
        field(
            &ShellConfig::andromedaOverviewCloseOnLaunchEnabled, "andromeda_overview_close_on_launch_enabled",
            RowSpec{
                .section = "overview",
                .group = "overview",
                .label = "shell.andromeda-overview-close-on-launch",
                .tags = "andromeda overview close app launch launcher",
            }
        ),
        field(&ShellConfig::polkitAgent, "polkit_agent"),
        field(
            &ShellConfig::automountDrives, "automount_drives",
            RowSpec{
                .section = "devices",
                .group = "removable-media",
                .label = "shell.automount-drives",
                .tags = "usb drive disk stick card mount removable",
            }
        ),
        enumField(
            &ShellConfig::passwordMaskStyle, "password_style", kPasswordMaskStyles,
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "security",
                .group = "authentication",
                .label = "shell.password-style",
                .tags = "polkit lock mask",
                .segmented = true,
            }
        ),
        field(
            &ShellConfig::settingsWindowTranslucent, "settings_window_translucent",
            RowSpec{
                .section = "appearance",
                .group = "glass",
                .label = "shell.settings-window-translucent",
                .tags = "settings window background alpha transparency translucent opacity",
            }
        ),
        field(
            &ShellConfig::appIconColorize, "app_icon_colorize",
            RowSpec{.section = "appearance", .group = "icons", .tags = "tint all application icons"}
        ),
        colorSpecField(&ShellConfig::appIconColor, "app_icon_color", /*alwaysEmit=*/false),
        field(&ShellConfig::launchAppsAsSystemdServices, "launch_apps_as_systemd_services"),
        field(
            &ShellConfig::clipboardEnabled, "clipboard_enabled",
            RowSpec{.section = "shell", .group = "clipboard", .tags = "clipboard history paste copy"}
        ),
        field(
            &ShellConfig::clipboardHistoryMaxEntries, "clipboard_history_max_entries", kClipboardHistoryMaxEntriesRange,
            RowSpec{
                .kind = RowSpec::Kind::Stepper,
                .section = "shell",
                .group = "clipboard",
                .tags = "clipboard history limit entries",
            }
        ),
        field(
            &ShellConfig::screenTimeEnabled, "screen_time_enabled",
            RowSpec{
                .section = "system",
                .group = "screen-time",
                .label = "shell.screen-time-enabled",
                .tags = "screen time usage tracking control center",
            }
        ),
        field(&ShellConfig::sharedGlContext, "shared_gl_context"),
        field(&ShellConfig::disableMipmaps, "disable_mipmaps"),
        enumField(
            &ShellConfig::clipboardAutoPaste, "clipboard_auto_paste", kClipboardAutoPasteModes,
            RowSpec{.kind = RowSpec::Kind::Select, .section = "shell", .group = "clipboard", .tags = "clipboard paste"}
        ),
        field(
            &ShellConfig::clipboardImageActionCommand, "clipboard_image_action_command",
            RowSpec{
                .kind = RowSpec::Kind::Text,
                .section = "shell",
                .group = "clipboard",
                .label = "shell.clipboard-image-action",
                .tags = "clipboard image action annotation editor external gimp satty gradia",
                .placeholderKey = "settings.schema.shell.clipboard-image-action.placeholder",
                .width = 320.0F,
            }
        ),
        pathStringField(&ShellConfig::avatarPath, "avatar_path"),
        subTable(&ShellConfig::shadow, "shadow", shellShadowSchema()),
        subTable(&ShellConfig::panel, "panel", shellPanelSchema()),
        subTable(&ShellConfig::launcher, "launcher", shellLauncherSchema()),
        subTable(&ShellConfig::windowSwitcher, "window_switcher", shellWindowSwitcherSchema()),
        subTable(&ShellConfig::shelf, "shelf", shellShelfSchema()),
        subTable(&ShellConfig::mpris, "mpris", shellMprisSchema()),
        subTable(&ShellConfig::screenshot, "screenshot", shellScreenshotSchema()),
        subTable(&ShellConfig::pictureText, "picture_text", shellPictureTextSchema()),
        subTable(&ShellConfig::session, "session", shellSessionSchema()),
        subTable(&ShellConfig::greeterSync, "greeter_sync", shellGreeterSyncSchema()),
    };
    return s;
  }

  const Schema<WallpaperConfig>& wallpaperSchema() {
    static const Schema<WallpaperConfig> s = {
        field(
            &WallpaperConfig::enabled, "enabled",
            RowSpec{
                .section = "wallpaper",
                .group = "general",
                .label = "wallpaper.enabled",
                .tags = "background image",
            }
        ),
        enumField(
            &WallpaperConfig::fillMode, "fill_mode", kWallpaperFillModes,
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "wallpaper",
                .group = "general",
                .tags = "scale aspect",
                .segmented = true,
            }
        ),
        colorSpecField(
            &WallpaperConfig::fillColor, "fill_color", /*alwaysEmit=*/true,
            RowSpec{
                .kind = RowSpec::Kind::Color,
                .section = "wallpaper",
                .group = "general",
                .tags = "background solid color",
                .allowNone = true,
            }
        ),
        enumArrayField(
            &WallpaperConfig::transitions, "transition", kWallpaperTransitions, std::optional<WallpaperTransition>{}
        ),
        field(&WallpaperConfig::transitionOnStartup, "transition_on_startup"),
        pathStringField(&WallpaperConfig::directory, "directory"),
        pathStringField(
            &WallpaperConfig::directoryLight, "directory_light",
            RowSpec{
                .kind = RowSpec::Kind::Text,
                .section = "wallpaper",
                .group = "directories",
                .tags = "folder path light theme",
                .placeholderKey = "settings.schema.wallpaper.directory-light.placeholder",
                .browse = RowSpec::Browse::Folder,
            }
        ),
        pathStringField(
            &WallpaperConfig::directoryDark, "directory_dark",
            RowSpec{
                .kind = RowSpec::Kind::Text,
                .section = "wallpaper",
                .group = "directories",
                .tags = "folder path dark theme",
                .placeholderKey = "settings.schema.wallpaper.directory-dark.placeholder",
                .browse = RowSpec::Browse::Folder,
            }
        ),
        field(
            &WallpaperConfig::perMonitorDirectories, "per_monitor_directories",
            RowSpec{.section = "wallpaper", .group = "directories", .tags = "per display folder"}
        ),
        subTable(&WallpaperConfig::automation, "automation", wallpaperAutomationSchema()),
        namedMap<WallpaperConfig, WallpaperMonitorOverride>(
            &WallpaperConfig::monitorOverrides, "monitor", wallpaperMonitorSchema(),
            [](WallpaperMonitorOverride& o, std::string_view name) { o.match = std::string(name); },
            [](const WallpaperMonitorOverride& o) { return o.match; }
        ),
    };
    return s;
  }

  const Schema<HooksConfig>& hooksSchema() {
    // One field per HookKind, keyed by its canonical name. A value may be a single
    // command string or an array; empty entries are dropped (matching the legacy
    // setHookCommandsFromNode). Every kind is always emitted, even when empty.
    static const Schema<HooksConfig> s = [] {
      Schema<HooksConfig> fields;
      for (std::size_t i = 0; i < static_cast<std::size_t>(HookKind::Count); ++i) {
        const std::string_view key = hookKindKey(static_cast<HookKind>(i));
        fields.push_back(
            custom<HooksConfig>(
                key,
                [i, key](const toml::table& tbl, HooksConfig& out, std::string_view parentPath, Diagnostics& diag) {
                  auto& vec = out.commands[i];
                  vec.clear();
                  const auto* node = tbl.get(key);
                  if (node == nullptr) {
                    return;
                  }
                  if (const auto* str = node->as_string()) {
                    if (!str->get().empty()) {
                      vec.push_back(str->get());
                    }
                    return;
                  }
                  if (const auto* arr = node->as_array()) {
                    for (auto& v : readStringArray(*arr, joinPath(parentPath, key), diag)) {
                      if (!v.empty()) {
                        vec.push_back(std::move(v));
                      }
                    }
                  } else {
                    warnWrongType(diag, joinPath(parentPath, key), *node, "a string or an array of strings");
                  }
                },
                [i, key](toml::table& tbl, const HooksConfig& in) {
                  toml::array arr;
                  for (const auto& cmd : in.commands[i]) {
                    arr.push_back(cmd);
                  }
                  tbl.insert_or_assign(key, std::move(arr));
                }
            )
        );
      }
      // Only written when a rule is off, so configs without disabled rules keep their shape.
      fields.push_back(
          custom<HooksConfig>(
              "disabled",
              [](const toml::table& tbl, HooksConfig& out, std::string_view parentPath, Diagnostics& diag) {
                for (auto& vec : out.disabled) {
                  vec.clear();
                }
                const auto* node = tbl.get("disabled");
                if (node == nullptr) {
                  return;
                }
                const auto* table = node->as_table();
                if (table == nullptr) {
                  warnWrongType(diag, joinPath(parentPath, "disabled"), *node, "a table of string arrays");
                  return;
                }
                for (std::size_t i = 0; i < static_cast<std::size_t>(HookKind::Count); ++i) {
                  const std::string_view key = hookKindKey(static_cast<HookKind>(i));
                  if (const auto* arr = table->get_as<toml::array>(key)) {
                    out.disabled[i] = readStringArray(*arr, joinPath(joinPath(parentPath, "disabled"), key), diag);
                  }
                }
              },
              [](toml::table& tbl, const HooksConfig& in) {
                toml::table disabled;
                for (std::size_t i = 0; i < static_cast<std::size_t>(HookKind::Count); ++i) {
                  if (in.disabled[i].empty()) {
                    continue;
                  }
                  toml::array arr;
                  for (const auto& cmd : in.disabled[i]) {
                    arr.push_back(cmd);
                  }
                  disabled.insert_or_assign(hookKindKey(static_cast<HookKind>(i)), std::move(arr));
                }
                if (!disabled.empty()) {
                  tbl.insert_or_assign("disabled", std::move(disabled));
                }
              }
          )
      );
      return fields;
    }();
    return s;
  }

  const Schema<CalendarConfig::Reminders>& calendarRemindersSchema() {
    const auto reminder = [](std::string_view label, std::string_view tags,
                             RowSpec::Kind kind = RowSpec::Kind::Toggle) {
      return RowSpec{.kind = kind, .section = "calendar", .group = "calendar-reminders", .label = label, .tags = tags};
    };
    static const Schema<CalendarConfig::Reminders> s = {
        field(
            &CalendarConfig::Reminders::enabled, "enabled",
            reminder("services.calendar-reminders", "calendar reminder notification alarm upcoming")
        ),
        field(
            &CalendarConfig::Reminders::defaultLeadMinutes, "default_lead_minutes", kReminderLeadMinutesRange,
            reminder(
                "services.calendar-reminder-lead", "calendar reminder lead minutes before default",
                RowSpec::Kind::Slider
            )
        ),
    };
    return s;
  }

  const Schema<CalendarConfig>& calendarSchema() {
    static const Schema<CalendarConfig> s = {
        field(
            &CalendarConfig::enabled, "enabled",
            RowSpec{
                .section = "calendar",
                .group = "general",
                .label = "services.calendar",
                .tags = "calendar events caldav google",
            }
        ),
        field(
            &CalendarConfig::dedupeEvents, "dedupe_events",
            RowSpec{
                .section = "calendar",
                .group = "general",
                .label = "services.calendar-dedupe-events",
                .tags = "calendar events duplicate merge",
            }
        ),
        subTable(&CalendarConfig::reminders, "reminders", calendarRemindersSchema()),
        namedMap<CalendarConfig, CalendarConfig::Account>(
            &CalendarConfig::accounts, "account", calendarAccountSchema(),
            [](CalendarConfig::Account& a, std::string_view id) { a.id = std::string(id); },
            [](const CalendarConfig::Account& a) { return a.id; }, true
        ),
    };
    return s;
  }

  const Schema<NotesConfig>& notesSchema() {
    static const Schema<NotesConfig> s = {
        field(
            &NotesConfig::reminders, "reminders",
            RowSpec{
                .section = "calendar",
                .group = "calendar-reminders",
                .label = "services.note-reminders",
                .tags = "note reminder notification alarm time",
            }
        ),
    };
    return s;
  }

  const Schema<StorageConfig>& storageSchema() {
    static const Schema<StorageConfig> s = {
        custom<StorageConfig>(
            "key_source",
            [](const toml::table& table, StorageConfig& out, std::string_view parentPath, Diagnostics& diag) {
              const auto value = table["key_source"].value<std::string>();
              if (!value.has_value()) {
                warnWrongType(table, "key_source", parentPath, diag, "a string");
                return;
              }
              const std::string source = StringUtils::trim(*value);
              if (source == "secret-service") {
                out.keySource = StorageKeySource::SecretService;
              } else if (source == "file") {
                out.keySource = StorageKeySource::File;
              } else {
                diag.error(joinPath(parentPath, "key_source"), R"(key_source must be "secret-service" or "file")");
              }
            },
            [](toml::table& table, const StorageConfig& in) {
              table.insert_or_assign("key_source", in.keySource == StorageKeySource::File ? "file" : "secret-service");
            }
        ),
        pathStringField(&StorageConfig::keyFile, "key_file"),
        finalize<StorageConfig>([](StorageConfig& out, std::string_view parentPath, Diagnostics& diag) {
          if (out.keySource == StorageKeySource::File) {
            if (out.keyFile.empty()) {
              diag.error(joinPath(parentPath, "key_file"), R"(storage with key_source = "file" requires key_file)");
            } else if (!std::filesystem::path(out.keyFile).is_absolute()) {
              diag.error(joinPath(parentPath, "key_file"), "key_file must resolve to an absolute path");
            }
          } else if (!out.keyFile.empty()) {
            diag.error(joinPath(parentPath, "key_file"), R"(key_file requires key_source = "file")");
          }
        }),
    };
    return s;
  }

  namespace {
    // Run collectUnknownKeys for `section`'s schema; false if the section name is
    // unknown. The single dispatch from a section name to its schema.
    bool collectUnknownInSection(std::string_view section, const toml::table& tbl, std::vector<std::string>& unknown) {
      if (const SectionSpec* spec = findSection(section); spec != nullptr) {
        spec->collectUnknown(tbl, unknown);
        return true;
      }
      // Schema-backed but not plain sections: their read/write shape is bespoke, so
      // they are custom root keys rather than SectionSpec rows.
      if (section == "desktop_widgets") {
        collectUnknownKeys(tbl, desktopWidgetsSchema(), section, unknown);
        return true;
      }
      if (section == "lockscreen_widgets") {
        collectUnknownKeys(tbl, lockscreenWidgetsSchema(), section, unknown);
        return true;
      }
      return false;
    }

    // Nested table mirroring path[from..] with a dummy leaf, so collectUnknownKeys
    // can report whether the deepest key is recognized.
    toml::table nestedFromPath(const std::vector<std::string>& path, std::size_t from) {
      toml::table root;
      toml::table* cur = &root;
      for (std::size_t i = from; i + 1 < path.size(); ++i) {
        cur->insert_or_assign(path[i], toml::table{});
        cur = cur->get(path[i])->as_table();
      }
      cur->insert_or_assign(path.back(), 0); // dummy leaf
      return root;
    }

    // Keys of one placed widget; "settings" holds the keys of its type.
    const std::unordered_set<std::string>& placedWidgetKeys() {
      static const std::unordered_set<std::string> keys = {
          "id",        "type",       "output",   "cx",     "cy",     "placement_width", "placement_height",
          "box_width", "box_height", "rotation", "flip_x", "flip_y", "enabled",         "settings",
      };
      return keys;
    }

    bool isKnownDesktopWidgetPath(const std::vector<std::string>& path) {
      if (path.size() == 2 && path[1] == "widget_order") {
        return true;
      }
      if (path.size() < 2 || path[1] != "widget") {
        return false;
      }
      if (path.size() <= 3) {
        return true;
      }
      if (!placedWidgetKeys().contains(path[3]) && !std::ranges::contains(kGridSpotKeys, path[3])) {
        return false;
      }
      return path.size() == 4 || path[3] == "settings";
    }
  } // namespace

  bool isKnownConfigPath(const std::vector<std::string>& path) {
    if (path.empty()) {
      return false;
    }
    const std::string& section = path[0];

    // Bar lives at the config root (named bars + monitor overrides), not a section
    // schema. {"bar"} / {"bar",name} / {"bar",name,"monitor"[,match]} are container
    // levels; deeper keys validate against the bar field schemas.
    if (section == "bar") {
      if (path.size() <= 2) {
        return true;
      }
      if (path[2] == "monitor") {
        if (path.size() <= 4) {
          return true;
        }
        std::vector<std::string> unknown;
        collectUnknownKeys(nestedFromPath(path, 4), barMonitorOverrideSchema(), "bar", unknown);
        return unknown.empty();
      }
      if (path.size() == 3 && (path[2] == "position" || path[2] == "name")) {
        return true; // emitted/keyed outside barFieldsSchema
      }
      std::vector<std::string> unknown;
      collectUnknownKeys(nestedFromPath(path, 2), barFieldsSchema(), "bar", unknown);
      return unknown.empty();
    }

    if (section == "desktop_widgets" && isKnownDesktopWidgetPath(path)) {
      return true;
    }

    // [plugin_settings."author/plugin"].<key>, open schema; keys validate against
    // the manifest in config_validate's validatePluginSettings, not here.
    if (section == "plugin_settings") {
      return path.size() <= 3;
    }

    if (path.size() < 2) {
      return false; // a bare section is not a setting path
    }
    std::vector<std::string> unknown;
    if (!collectUnknownInSection(section, nestedFromPath(path, 1), unknown)) {
      return false; // unknown section
    }
    return unknown.empty();
  }

  std::vector<std::string> settingPaths() {
    std::vector<std::string> paths;
    for (const SectionSpec& spec : sections()) {
      spec.listPaths(paths);
      paths.insert(paths.end(), spec.allowUnknownPaths.begin(), spec.allowUnknownPaths.end());
    }
    paths.insert(paths.end(), {"bar.order", "bar.<name>.position"});
    listSettingPaths(barFieldsSchema(), "bar.<name>", paths);
    listSettingPaths(barMonitorOverrideSchema(), "bar.<name>.monitor.<match>", paths);
    listSettingPaths(desktopWidgetsSchema(), "desktop_widgets", paths);
    listSettingPaths(lockscreenWidgetsSchema(), "lockscreen_widgets", paths);
    for (const std::string_view section : {"desktop_widgets", "lockscreen_widgets"}) {
      paths.push_back(joinPath(section, "widget_order"));
      for (const std::string& key : placedWidgetKeys()) {
        if (key != "settings") {
          paths.push_back(joinPath(joinPath(section, "widget.<id>"), key));
        }
      }
    }
    for (const std::string_view key : kGridSpotKeys) {
      paths.push_back(joinPath("desktop_widgets.widget.<id>", key));
    }
    return paths;
  }

  namespace {
    // Clamp ranges shared by the concrete BarConfig fields and the parallel
    // optional BarMonitorOverride fields, declared once so the two schemas can't
    // drift apart.
    constexpr Range<std::int64_t> kBarThicknessRange{10, 300};
    constexpr Range<std::int64_t> kBarRadiusRange{0, 500};
    constexpr Range<float> kBarCapsuleThicknessRange{0.1F, 1.0F};
    constexpr Range<float> kBarOpacityRange{0.0F, 1.0F};
    constexpr Range<float> kBarBorderWidthRange{0.0F, 20.0F};
    constexpr Range<float> kBarScaleRange{0.5F, 4.0F};
    constexpr Range<float> kBarCapsulePaddingRange{0.0F, 48.0F};
    constexpr Range<float> kBarCapsuleRadiusRangeF{0.0F, 80.0F};
    constexpr Range<double> kBarCapsuleRadiusRangeD{0.0, 80.0};
  } // namespace

  namespace {
    // optional<ColorSpec>, emitted only when set, read when present. Unlike
    // colorSpecField it does NOT treat an empty string as nullopt; it matches the
    // legacy bar/capsule_group reads (which parse whatever string is present).
    template <typename Struct>
    Field<Struct> optionalColorField(
        std::optional<ColorSpec> Struct::* member, std::string_view key, std::optional<RowSpec> row = std::nullopt
    ) {
      return custom<Struct>(
          key,
          [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics&) {
            if (!tbl.contains(key)) {
              return;
            }
            auto v = tbl[key].value<std::string>();
            if (!v) {
              throw std::runtime_error(joinPath(parentPath, key) + ": expected string ColorSpec");
            }
            out.*member = colorSpecFromConfigString(*v, joinPath(parentPath, key));
          },
          [member, key](toml::table& tbl, const Struct& in) {
            if ((in.*member).has_value()) {
              tbl.insert_or_assign(key, colorSpecToConfigString(*(in.*member)));
            }
          },
          std::move(row)
      );
    }

    // The capsule_border pair: a bool "specified" flag plus an optional<ColorSpec>.
    // A present key (even empty) sets specified=true; an empty value means "no
    // outline" (nullopt). Emitted only when specified, as the color or empty string.
    template <typename Struct>
    Field<Struct> capsuleBorderField(
        std::optional<ColorSpec> Struct::* colorMember, bool Struct::* specifiedMember, std::string_view key,
        std::optional<RowSpec> row = std::nullopt
    ) {
      return custom<Struct>(
          key,
          [colorMember, specifiedMember,
           key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics&) {
            if (!tbl.contains(key)) {
              return;
            }
            auto v = tbl[key].value<std::string>();
            if (!v) {
              throw std::runtime_error(joinPath(parentPath, key) + ": expected string ColorSpec");
            }
            out.*specifiedMember = true;
            if (StringUtils::trim(*v).empty()) {
              out.*colorMember = std::nullopt;
            } else {
              out.*colorMember = colorSpecFromConfigString(*v, joinPath(parentPath, key));
            }
          },
          [colorMember, specifiedMember, key](toml::table& tbl, const Struct& in) {
            if (in.*specifiedMember) {
              tbl.insert_or_assign(
                  key, (in.*colorMember).has_value() ? colorSpecToConfigString(*(in.*colorMember)) : std::string{}
              );
            }
          },
          std::move(row)
      );
    }

    // Like field(std::optional<std::string>…) but trims; a present-but-empty value stays unset so it inherits the
    // parent.
    template <typename Struct>
    Field<Struct> optionalTrimmedStringField(std::optional<std::string> Struct::* member, std::string_view key) {
      return custom<Struct>(
          key,
          [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
            if (auto v = tbl[key].value<std::string>()) {
              std::string trimmed = StringUtils::trim(*v);
              if (!trimmed.empty()) {
                out.*member = std::move(trimmed);
              }
            } else {
              warnWrongType(tbl, key, parentPath, diag, "a string");
            }
          },
          [member, key](toml::table& tbl, const Struct& in) {
            if ((in.*member).has_value()) {
              tbl.insert_or_assign(key, *(in.*member));
            }
          }
      );
    }

    const Schema<ShellSessionConfig::ShellSessionPowerConfig>& shellSessionPowerSchema() {
      using Power = ShellSessionConfig::ShellSessionPowerConfig;
      static const Schema<Power> s = {
          optionalTrimmedStringField(&Power::suspend, "suspend"),
          optionalTrimmedStringField(&Power::reboot, "reboot"),
          optionalTrimmedStringField(&Power::shutdown, "shutdown"),
          optionalTrimmedStringField(&Power::hibernate, "hibernate"),
          optionalTrimmedStringField(&Power::suspendThenHibernate, "suspend_then_hibernate"),
      };
      return s;
    }

    template <typename Struct>
    Field<Struct>
    optionalStringVectorField(std::optional<std::vector<std::string>> Struct::* member, std::string_view key) {
      return custom<Struct>(
          key,
          [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
            if (const auto* arr = tbl[key].as_array()) {
              out.*member = readStringArray(*arr, joinPath(parentPath, key), diag);
            } else {
              warnWrongType(tbl, key, parentPath, diag, "an array of strings");
            }
          },
          [member, key](toml::table& tbl, const Struct& in) {
            if ((in.*member).has_value()) {
              toml::array arr;
              for (const auto& v : *(in.*member)) {
                arr.push_back(v);
              }
              tbl.insert_or_assign(key, std::move(arr));
            }
          }
      );
    }

    template <typename Struct>
    Field<Struct> optionalIntField(
        std::optional<std::int32_t> Struct::* member, std::string_view key,
        std::optional<Range<std::int64_t>> range = std::nullopt
    ) {
      return custom<Struct>(
          key,
          [member, key, range](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
            if (auto v = tbl[key].value<std::int64_t>()) {
              const std::int64_t value = range ? applyRange(*v, *range) : *v;
              out.*member = static_cast<std::int32_t>(value);
            } else {
              warnWrongType(tbl, key, parentPath, diag, "an integer");
            }
          },
          [member, key](toml::table& tbl, const Struct& in) {
            if ((in.*member).has_value()) {
              tbl.insert_or_assign(key, static_cast<std::int64_t>(*(in.*member)));
            }
          }
      );
    }

    template <typename Struct>
    Field<Struct>
    optionalFloatField(std::optional<float> Struct::* member, std::string_view key, std::optional<Range<float>> range) {
      return custom<Struct>(
          key,
          [member, key, range](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
            if (auto v = finiteDouble(tbl[key])) {
              auto value = static_cast<float>(*v);
              if (range) {
                value = applyRange(value, *range);
              }
              out.*member = value;
            } else {
              warnUnusableNumber(tbl, key, parentPath, diag);
            }
          },
          [member, key](toml::table& tbl, const Struct& in) {
            if ((in.*member).has_value()) {
              tbl.insert_or_assign(key, static_cast<double>(*(in.*member)));
            }
          }
      );
    }

    template <typename Struct>
    Field<Struct> optionalDoubleField(
        std::optional<double> Struct::* member, std::string_view key, std::optional<Range<double>> range = std::nullopt,
        std::optional<RowSpec> row = std::nullopt
    ) {
      if (row && range && !row->range.min) {
        row->range = *range;
      }
      return custom<Struct>(
          key,
          [member, key, range](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
            if (auto v = finiteDouble(tbl[key])) {
              out.*member = range ? applyRange(*v, *range) : *v;
            } else {
              warnUnusableNumber(tbl, key, parentPath, diag);
            }
          },
          [member, key](toml::table& tbl, const Struct& in) {
            if ((in.*member).has_value()) {
              tbl.insert_or_assign(key, *(in.*member));
            }
          },
          std::move(row)
      );
    }

    const Schema<BarCapsuleGroupStyle>& barCapsuleGroupSchema() {
      static const Schema<BarCapsuleGroupStyle> s = {
          // id is trimmed; empty-id rows are dropped by the consuming keep predicate.
          custom<BarCapsuleGroupStyle>(
              "id",
              [](const toml::table& tbl, BarCapsuleGroupStyle& out, std::string_view parentPath, Diagnostics& diag) {
                if (auto v = tbl["id"].value<std::string>()) {
                  out.id = StringUtils::trim(*v);
                } else {
                  warnWrongType(tbl, "id", parentPath, diag, "a string");
                }
              },
              [](toml::table& tbl, const BarCapsuleGroupStyle& in) { tbl.insert_or_assign("id", in.id); }
          ),
          field(&BarCapsuleGroupStyle::enabled, "enabled"),
          field(&BarCapsuleGroupStyle::members, "members"),
          colorField(&BarCapsuleGroupStyle::fill, "fill"),
          capsuleBorderField(&BarCapsuleGroupStyle::border, &BarCapsuleGroupStyle::borderSpecified, "border"),
          field(&BarCapsuleGroupStyle::borderWidth, "border_width", kBarCapsuleBorderWidthRange),
          optionalColorField(&BarCapsuleGroupStyle::foreground, "foreground"),
          field(&BarCapsuleGroupStyle::padding, "padding", kBarCapsulePaddingRange),
          optionalFloatField(&BarCapsuleGroupStyle::radius, "radius", kBarCapsuleRadiusRangeF),
          field(&BarCapsuleGroupStyle::opacity, "opacity", kBarOpacityRange),
          field(&BarCapsuleGroupStyle::accordion, "accordion"),
          field(&BarCapsuleGroupStyle::hoverAsOne, "hover_as_one"),
          enumField(&BarCapsuleGroupStyle::accordionDirection, "accordion_direction", kBarAccordionDirections),
          retiredField<BarCapsuleGroupStyle>("accordion_duration"),
          optionalIntField(&BarCapsuleGroupStyle::accordionDelayMs, "accordion_delay_ms", kBarCapsuleAccordionMsRange),
          optionalIntField(&BarCapsuleGroupStyle::widgetSpacing, "widget_spacing"),
      };
      return s;
    }

    const Schema<DockMonitorOverride>& dockMonitorOverrideSchema() {
      static const Schema<DockMonitorOverride> s = {
          field(&DockMonitorOverride::match, "match"),
          optionalBoolField(&DockMonitorOverride::enabled, "enabled"),
          optionalEnumField(&DockMonitorOverride::place, "place", kDockPlaces),
          optionalEnumField(&DockMonitorOverride::position, "position", kDockEdges),
          optionalBoolField(&DockMonitorOverride::activeMonitorOnly, "active_monitor_only"),
          optionalIntField(&DockMonitorOverride::iconSize, "icon_size", kDockIconSizeRange),
          optionalBoolField(&DockMonitorOverride::compositorBlur, "compositor_blur"),
          optionalIntField(&DockMonitorOverride::radius, "radius", kDockRadiusRange),
          optionalBoolField(&DockMonitorOverride::showRunning, "show_running"),
          optionalEnumField(&DockMonitorOverride::hide, "hide", kChromeHidings),
          optionalBoolField(&DockMonitorOverride::magnification, "magnification"),
          optionalFloatField(
              &DockMonitorOverride::magnificationScale, "magnification_scale", kDockMagnificationScaleRange
          ),
          optionalBoolField(&DockMonitorOverride::showDots, "show_dots"),
          optionalBoolField(&DockMonitorOverride::runningBar, "running_bar"),
          optionalBoolField(&DockMonitorOverride::showTrash, "show_trash"),
          optionalBoolField(&DockMonitorOverride::showStacks, "show_stacks"),
          optionalEnumField(&DockMonitorOverride::launcherPosition, "launcher_position", kDockLauncherPositions),
          field(&DockMonitorOverride::launcherIcon, "launcher_icon"),
          optionalStringVectorField(&DockMonitorOverride::pinned, "pinned"),
      };
      return s;
    }
  } // namespace

  const Schema<DesktopIconsConfig>& desktopIconsSchema() {
    static constexpr Range<std::int64_t> kIconSizes{48, 80, 16};
    static const Schema<DesktopIconsConfig> s = {
        field(
            &DesktopIconsConfig::enabled, "enabled",
            RowSpec{.section = "desktop", .group = "icons", .label = "desktop.icons", .tags = "desktop icons files shortcuts"}
        ),
        enumField(
            &DesktopIconsConfig::startCorner, "start_corner", kDesktopIconsCorners,
            RowSpec{.kind = RowSpec::Kind::Select, .section = "desktop", .group = "icons",
                    .label = "desktop.icons-start-corner", .tags = "desktop icons corner arrange", .segmented = true}
        ),
        field(
            &DesktopIconsConfig::iconSize, "icon_size", kIconSizes,
            RowSpec{.kind = RowSpec::Kind::Slider, .section = "desktop", .group = "icons", .label = "desktop.icons-size",
                    .tags = "desktop icons size small medium large", .integer = true, .suffix = "px",
                    .range = {48.0, 80.0, 16.0}}
        ),
        field(
            &DesktopIconsConfig::stacks, "stacks",
            RowSpec{.section = "desktop", .group = "icons", .label = "desktop.icons-stacks",
                    .tags = "desktop icons stacks group kind"}
        ),
        field(
            &DesktopIconsConfig::snapToGrid, "snap_to_grid",
            RowSpec{.section = "desktop", .group = "icons", .label = "desktop.icons-snap-to-grid",
                    .tags = "desktop icons grid align free position"}
        ),
    };
    return s;
  }

  const Schema<DockConfig>& dockSchema() {
    static const Schema<DockConfig> s = {
        field(
            &DockConfig::enabled, "enabled",
            RowSpec{.section = "dock", .group = "general", .tags = "launcher apps"}
        ),
        enumField(&DockConfig::place, "place", kDockPlaces),
        enumField(
            &DockConfig::position, "position", kDockEdges,
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "dock",
                .group = "layout",
                .title = "shared.position",
                .tags = "edge",
                .segmented = true,
            }
        ),
        field(
            &DockConfig::activeMonitorOnly, "active_monitor_only",
            RowSpec{.section = "dock", .group = "position-spacing", .tags = "monitor"}
        ),
        field(
            &DockConfig::compositorBlur, "compositor_blur",
            RowSpec{.section = "dock", .group = "effects", .tags = "blur background effect"}
        ),
        field(
            &DockConfig::showRunning, "show_running", RowSpec{.section = "dock", .group = "behavior", .tags = "windows"}
        ),
        enumField(
            &DockConfig::hide, "hide", kChromeHidings,
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "dock",
                .group = "behavior",
                .title = "shared.hide",
                .tags = "autohide auto hide covered overlap window",
                .segmented = true,
            }
        ),
        field(
            &DockConfig::magnification, "magnification",
            RowSpec{.section = "dock", .group = "focus-styling", .tags = "magnify zoom mac"}
        ),
        field(
            &DockConfig::magnificationScale, "magnification_scale", kDockMagnificationScaleRange,
            RowSpec{.kind = RowSpec::Kind::Slider, .section = "dock", .group = "focus-styling", .tags = "magnify zoom"}
        ),
        field(&DockConfig::showDots, "show_dots"),
        field(&DockConfig::runningBar, "running_bar"),
        field(
            &DockConfig::showTrash, "show_trash", RowSpec{.section = "dock", .group = "behavior", .tags = "trash bin"}
        ),
        field(
            &DockConfig::showStacks, "show_stacks",
            RowSpec{.section = "dock", .group = "behavior", .tags = "downloads shelf stacks"}
        ),
        enumField(
            &DockConfig::launcherPosition, "launcher_position", kDockLauncherPositions,
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "dock",
                .group = "layout",
                .tags = "launcher apps grid",
                .segmented = true,
            }
        ),
        field(
            &DockConfig::launcherIcon, "launcher_icon",
            RowSpec{
                .kind = RowSpec::Kind::Text,
                .section = "dock",
                .group = "dock-launcher",
                .tags = "launcher apps icon glyph",
                .placeholder = "grain",
            }
        ),
        field(&DockConfig::pinned, "pinned"),
        namedMap<DockConfig, DockMonitorOverride>(
            &DockConfig::monitorOverrides, "monitor", dockMonitorOverrideSchema(),
            [](DockMonitorOverride& out, std::string_view name) {
              out.tableName = name;
              out.match = name;
            },
            [](const DockMonitorOverride& in) { return in.tableName; }
        ),
    };
    return s;
  }

  const Schema<BarConfig>& barFieldsSchema() {
    static const Schema<BarConfig> s = {
        field(
            &BarConfig::enabled, "enabled",
            RowSpec{.section = "bar", .group = "general", .tags = "visible"}
        ),
        enumField(
            &BarConfig::hide, "hide", kChromeHidings,
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "bar",
                .group = "general",
                .title = "shared.hide",
                .tags = "autohide auto hide covered overlap window",
                .segmented = true,
            }
        ),
        field(
            &BarConfig::thickness, "thickness", kBarThicknessRange,
            RowSpec{
                .kind = RowSpec::Kind::Slider,
                .section = "bar",
                .group = "layout",
                .tags = "height width",
                .range = {10.0F, 120.0F, 1.0F},
            }
        ),
        optionalFloatField(&BarConfig::solidOpacity, "solid_opacity", kUnitRange),
        field(
            &BarConfig::compositorBlur, "compositor_blur",
            RowSpec{.section = "bar", .group = "effects", .tags = "blur frosted background effect wayland"}
        ),
        field(
            &BarConfig::islands, "islands",
            RowSpec{.section = "bar", .group = "effects", .tags = "islands floating pills sections"}
        ),
        field(&BarConfig::borderWidth, "border_width", kBarBorderWidthRange),
        field(&BarConfig::radiusTopLeft, "radius_top_left", kBarRadiusRange),
        field(&BarConfig::radiusTopRight, "radius_top_right", kBarRadiusRange),
        field(&BarConfig::radiusBottomLeft, "radius_bottom_left", kBarRadiusRange),
        field(&BarConfig::radiusBottomRight, "radius_bottom_right", kBarRadiusRange),
        field(&BarConfig::marginEnds, "margin_ends"),
        field(&BarConfig::marginEdge, "margin_edge"),
        field(&BarConfig::paddingEnd, "padding_end"),
        field(&BarConfig::padding, "padding"),
        field(&BarConfig::widgetSpacing, "widget_spacing"),
        field(&BarConfig::shadow, "shadow"),
        field(&BarConfig::capsuleThickness, "capsule_thickness", kBarCapsuleThicknessRange),
        field(
            &BarConfig::scale, "scale", kBarScaleRange,
            RowSpec{
                .kind = RowSpec::Kind::Slider,
                .section = "bar",
                .group = "layout",
                .label = "bar.content-scale",
                .tags = "zoom size",
                .range = {0.5F, 4.0F, 0.05F},
            }
        ),
        field(
            &BarConfig::startWidgets, "start",
            RowSpec{.kind = RowSpec::Kind::List, .section = "bar", .group = "widget-list", .label = "bar.start-widgets", .tags = "left"}
        ),
        field(
            &BarConfig::centerWidgets, "center",
            RowSpec{.kind = RowSpec::Kind::List, .section = "bar", .group = "widget-list", .label = "bar.center-widgets", .tags = "middle"}
        ),
        field(
            &BarConfig::endWidgets, "end",
            RowSpec{.kind = RowSpec::Kind::List, .section = "bar", .group = "widget-list", .label = "bar.end-widgets", .tags = "right"}
        ),
        arrayOf<BarConfig, BarCapsuleGroupStyle>(
            &BarConfig::widgetCapsuleGroups, "capsule_group", barCapsuleGroupSchema(),
            [](const BarCapsuleGroupStyle& g) { return !g.id.empty(); }
        ),
        optionalDoubleField(&BarConfig::widgetCapsuleRadius, "capsule_radius", kBarCapsuleRadiusRangeD),
        field(
            &BarConfig::showTooltip, "show_tooltip",
            RowSpec{.section = "bar", .group = "widgets", .tags = "tooltip hover"}
        ),
        field(&BarConfig::actions, "actions"),
    };
    return s;
  }

  const Schema<BarMonitorOverride>& barMonitorOverrideSchema() {
    static const Schema<BarMonitorOverride> s = {
        field(&BarMonitorOverride::match, "match"),
        field(&BarMonitorOverride::position, "position"),
        optionalBoolField(&BarMonitorOverride::enabled, "enabled"),
        optionalEnumField(&BarMonitorOverride::hide, "hide", kChromeHidings),
        optionalIntField(&BarMonitorOverride::thickness, "thickness", kBarThicknessRange),
        optionalBoolField(&BarMonitorOverride::compositorBlur, "compositor_blur"),
        optionalFloatField(&BarMonitorOverride::borderWidth, "border_width", kBarBorderWidthRange),
        optionalIntField(&BarMonitorOverride::radiusTopLeft, "radius_top_left", kBarRadiusRange),
        optionalIntField(&BarMonitorOverride::radiusTopRight, "radius_top_right", kBarRadiusRange),
        optionalIntField(&BarMonitorOverride::radiusBottomLeft, "radius_bottom_left", kBarRadiusRange),
        optionalIntField(&BarMonitorOverride::radiusBottomRight, "radius_bottom_right", kBarRadiusRange),
        optionalIntField(&BarMonitorOverride::marginEnds, "margin_ends"),
        optionalIntField(&BarMonitorOverride::marginEdge, "margin_edge"),
        optionalIntField(&BarMonitorOverride::padding, "padding"),
        optionalIntField(&BarMonitorOverride::widgetSpacing, "widget_spacing"),
        optionalFloatField(&BarMonitorOverride::scale, "scale", kBarScaleRange),
        optionalBoolField(&BarMonitorOverride::shadow, "shadow"),
        optionalFloatField(&BarMonitorOverride::capsuleThickness, "capsule_thickness", kBarCapsuleThicknessRange),
        optionalStringVectorField(&BarMonitorOverride::startWidgets, "start"),
        optionalStringVectorField(&BarMonitorOverride::centerWidgets, "center"),
        optionalStringVectorField(&BarMonitorOverride::endWidgets, "end"),
        optionalDoubleField(&BarMonitorOverride::widgetCapsuleRadius, "capsule_radius", kBarCapsuleRadiusRangeD),
        optionalBoolField(&BarMonitorOverride::showTooltip, "show_tooltip"),
        // capsule_group: read-only here (overrides serialize via the resolved bar).
        custom<BarMonitorOverride>(
            "capsule_group",
            [](const toml::table& tbl, BarMonitorOverride& out, std::string_view parentPath, Diagnostics& diag) {
              const auto* arr = tbl["capsule_group"].as_array();
              if (arr == nullptr) {
                warnWrongType(tbl, "capsule_group", parentPath, diag, "an array of tables");
                return;
              }
              std::vector<BarCapsuleGroupStyle> groups;
              for (std::size_t index = 0; index < arr->size(); ++index) {
                const auto& node = (*arr)[index];
                const auto* sub = node.as_table();
                if (sub == nullptr) {
                  warnWrongType(
                      diag, joinPath(parentPath, "capsule_group") + '[' + std::to_string(index) + ']', node, "a table"
                  );
                  continue;
                }
                BarCapsuleGroupStyle g{};
                readInto(*sub, g, barCapsuleGroupSchema(), joinPath(parentPath, "capsule_group"), diag);
                if (!g.id.empty()) {
                  groups.push_back(std::move(g));
                }
              }
              out.widgetCapsuleGroups = std::move(groups);
            },
            [](toml::table&, const BarMonitorOverride&) {}
        ),
    };
    return s;
  }

  const Schema<AccessibilityConfig>& accessibilitySchema() {
    static const Schema<AccessibilityConfig> s = {
        field(
            &AccessibilityConfig::textScale, "text_scale", kTextScaleRange,
            RowSpec{
                .kind = RowSpec::Kind::Slider,
                .section = "text-scale",
                .group = "accessibility",
                .label = "appearance.text-scale",
                .tags = "size font text larger smaller",
            }
        ),
        field(
            &AccessibilityConfig::uiScale, "ui_scale", kUiScaleRange,
            RowSpec{
                .kind = RowSpec::Kind::Slider,
                .section = "text-scale",
                .group = "accessibility",
                .label = "appearance.ui-scale",
                .tags = "size scale interface zoom panels",
            }
        ),
        field(
            &AccessibilityConfig::highContrast, "high_contrast",
            RowSpec{
                .section = "text-scale",
                .group = "accessibility",
                .label = "accessibility.high-contrast",
                .tags = "accessibility high contrast visually impaired",
            }
        ),
        field(
            &AccessibilityConfig::flashScreenOnAlerts, "flash_screen_on_alerts",
            RowSpec{
                .section = "accessibility",
                .group = "accessibility",
                .label = "accessibility.flash-screen-on-alerts",
                .tags = "accessibility hearing deaf visual bell flash notification sound",
            }
        ),
        field(&AccessibilityConfig::liveCaptions, "live_captions"),
        enumField(&AccessibilityConfig::captionsSource, "captions_source", kCaptionsSources),
        enumField(&AccessibilityConfig::captionsSize, "captions_size", kCaptionsSizes),
        field(&AccessibilityConfig::captionsInScreenshots, "captions_in_screenshots"),
        field(&AccessibilityConfig::captionsLanguage, "captions_language"),
        field(&AccessibilityConfig::dictationLanguage, "dictation_language"),
        field(&AccessibilityConfig::readVoice, "read_voice"),
        field(&AccessibilityConfig::readRate, "read_rate", Range<float>{0.5F, 3.0F}),
    };
    return s;
  }

} // namespace noctalia::config::schema
