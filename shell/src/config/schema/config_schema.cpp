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
