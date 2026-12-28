#include "config/schema/config_schema.h"

#include "config/config_types.h"
#include "config/feature_settings.h"
#include "config/schema/config_sections.h"
#include "config/schema/diagnostics.h"
#include "config/schema/engine.h"
#include "config/schema/ranges.h"
#include "core/input/key_chord.h"
#include "util/file_utils.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace andromeda::config::schema {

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

  namespace {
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
  } // namespace

  const Schema<ShellConfig::ShadowConfig>& shellShadowRowsSchema() { return shellShadowSchema(); }

  const Schema<ShellConfig::PanelConfig>& panelSchema() { return shellPanelSchema(); }

  const Schema<ShellConfig>& shellSchema() {
    static const Schema<ShellConfig> own = {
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
        subTable(&ShellConfig::mpris, "mpris", shellMprisSchema()),
        subTable(&ShellConfig::pictureText, "picture_text", shellPictureTextSchema()),
        subTable(&ShellConfig::greeterSync, "greeter_sync", shellGreeterSyncSchema()),
    };
    // Warnings come in the order of the fields.
    static const Schema<ShellConfig> s = withFeatureTables(own, &ShellConfig::features, "shell");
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

  namespace {
    // Run collectUnknownKeys for `section`'s schema; false if the section name is
    // unknown. The single dispatch from a section name to its schema.
    bool collectUnknownInSection(std::string_view section, const toml::table& tbl, std::vector<std::string>& unknown) {
      if (const SectionSpec* spec = findSection(section); spec != nullptr) {
        spec->collectUnknown(tbl, unknown);
        return true;
      }
      return false;
    }

  } // namespace

  bool isKnownConfigPath(const std::vector<std::string>& path) {
    if (path.empty()) {
      return false;
    }
    const std::string& section = path[0];

    // A section whose paths its collectUnknown cannot answer.
    if (const SectionSpec* spec = findSection(section); spec != nullptr && spec->knowsPath) {
      return spec->knowsPath(path);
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
    return paths;
  }

} // namespace andromeda::config::schema
