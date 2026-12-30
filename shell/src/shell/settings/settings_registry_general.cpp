#include "shell/settings/settings_registry_internal.h"
#include "shell/desktop_layout/desktop_layout.h"
#include "config/app_icon_settings.h"
#include "config/accessibility_settings_schema.h"
#include "config/config_service.h"
#include "config/shadow_settings.h"
#include "config/shadow_settings_schema.h"
#include "config/theme_settings_schema.h"
#include "widgets/placed_widgets.h"

#include "config/config_types.h"
#include "control_center/control_center_settings_schema.h"
#include "config/schema/config_schema.h"
#include "config/schema/ranges.h"
#include "core/files/directory_scanner.h"
#include "core/log.h"
#include "core/process/process.h"
#include "desktop_icons/desktop_icons_settings_schema.h"
#include "dock/dock_panel.h"
#include "dock/dock_settings_schema.h"
#include "i18n/i18n.h"
#include "launcher/launcher_settings_schema.h"
#include "launcher/panel_catalog.h"
#include "pipewire/sound_player.h"
#include "bar/widget_gesture.h"
#include "shell/bar/widget_gesture_defaults.h"
#include "shell/shortcuts/shortcut_registry.h"
#include "shell/color_spec_picker.h"
#include "shell/hot_corners/hot_corners_settings_schema.h"
#include "shell/osk/osk_settings_schema.h"
#include "shell/settings/bar_shown_lanes.h"
#include "shell/settings/duration_choices.h"
#include "shell/settings/settings_choices.h"
#include "shell/settings/settings_content_common.h"
#include "wallpaper/wallpaper_paths.h"
#include "wallpaper/wallpaper_settings_schema.h"
#include "system/sysmon_threshold_profile.h"
#include "system/system_font.h"
#include "theme/builtin_palettes.h"
#include "ui/app_icon_colorization.h"
#include "util/file_utils.h"
#include "util/string_utils.h"
#include "compositors/settings_control.h"
#include "tokens/dock.h"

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

  void registry_detail::add_appearance_settings(RegistryContext& ctx) {
    using i18n::tr;
    const auto& cfg = ctx.cfg;
    const auto& env = ctx.env;
    auto& entries = ctx.entries;
    auto& shellRows = ctx.shellRows;

    // Appearance
    auto themeRows = generateSchemaEntries(themeSettingsSchema(), themeSettings(cfg), {"theme"});
    shellRows = generateSchemaEntries(andromeda::config::schema::shellSchema(), cfg.shell, {"shell"}, &env);
    for (const auto* key : {"mode", "shell_mode", "source"}) {
      appendRow(entries, themeRows, key);
    }
    {
      // Desktop Layout gallery: one pick writes every part; the current one is read back from the parts.
      const std::string current = desktop_layout::current(cfg, env.compositorSettings);
      std::vector<SelectOption> options;
      for (const std::string_view preset : desktop_layout::kPresets) {
        options.push_back(SelectOption{std::string(preset), tr("settings.desktop-layout.options." + std::string(preset))});
      }
      const auto now = std::make_shared<const desktop_layout::Snapshot>(
          desktop_layout::snapshot(cfg, env.compositorSettings, env.layoutGlassStashed, env.layoutBarStashed)
      );
      // Board section 6: after a later change no preset is selected and a fifth picture shows the desktop as it is.
      if (current == desktop_layout::kCustom) {
        options.push_back(SelectOption{std::string(desktop_layout::kCustom), tr("settings.desktop-layout.custom")});
      }
      SelectSetting select{std::move(options), current};
      select.tiles = true;
      select.groupedCommit = [now](std::string_view value, const std::vector<std::string>& /*primaryPath*/) {
        // The custom card is the current state: picking it changes nothing.
        return desktop_layout::writes(value, *now);
      };
      select.groupedClears = [now](std::string_view value) { return desktop_layout::clears(value, *now); };
      select.groupedStash = [now](std::string_view value) { return desktop_layout::stash(value, *now); };
      entries.push_back(makeEntry(
          SettingsSection::Dock, "desktop-layout", tr("settings.desktop-layout.label"),
          std::string(),
          {"shell", "desktop_layout"}, std::move(select),
          "desktop layout preset macos windows taskbar tiling dock bar look like"
      ));
    }
    appendGroup(entries, themeRows, "theme");
    {
      const std::string systemFontLabel = tr("settings.schema.appearance.font-family.system");
      SettingControl fontFamilyControl =
          TextSetting{.value = std::string(system_font::themeFamily()), .placeholder = systemFontLabel,
                      .browseFileExtensions = {}, .emptyValue = "system"};
      if (!env.fontFamilies.empty()) {
        // "system" is the theme font value for the desktop interface font (system_font::themeFamily).
        std::vector<SelectOption> fontOptions{SelectOption{.value = "system", .label = systemFontLabel}};
        fontOptions.insert(fontOptions.end(), env.fontFamilies.begin(), env.fontFamilies.end());
        fontFamilyControl = SearchPickerSetting{
            .options = std::move(fontOptions),
            .selectedValue = std::string(Tokens::fontFamily),
            .placeholder = systemFontLabel,
            .emptyText = tr("ui.controls.search-picker.empty"),
            .preferredHeight = 280.0F,
        };
      }
      entries.push_back(makeEntry(
          SettingsSection::TextScale, "text", tr("settings.schema.appearance.font-family.label"),
          tr("settings.schema.appearance.font-family.description"),
          {std::string(ConfigService::kThemeOverridesRoot), "font.ui"},
          std::move(fontFamilyControl), "typeface"
      ));
    }
    appendRow(entries, shellRows, "lang");
    appendRow(entries, shellRows, "corner_radius_scale");
    appendRow(entries, shellRows, "app_icon_colorize");
    {
      const SettingVisibility colorizeOn = [](const Config& c) { return appIconSettings(c).colorize; };
      AppIconSettings colorized = appIconSettings(cfg);
      colorized.colorize = true;
      const ColorSpec pickerColor = appIconSettings(cfg).color.value_or(*effectiveAppIconTint(colorized));
      auto e = makeEntry(
          SettingsSection::Appearance, "icons", tr("settings.schema.appearance.app-icon-color.label"),
          tr("settings.schema.appearance.app-icon-color.description"), {"shell", "app_icon_color"},
          colorSpecPicker(pickerColor), "color role dock tray application icons"
      );
      e.visibleWhen = colorizeOn;
      entries.push_back(std::move(e));
    }
    auto accessibilityRows =
        generateSchemaEntries(accessibilitySettingsSchema(), accessibilitySettings(cfg), {"accessibility"});
    appendRow(entries, accessibilityRows, "text_scale");
    appendRow(entries, accessibilityRows, "ui_scale");
    // On andromeda the compositor's appearance.increase_contrast row replaces this one.
    if (env.compositorSettings == nullptr) {
      appendRow(entries, accessibilityRows, "high_contrast");
    }
    if (env.setMonoAudio) {
      entries.push_back(makeEntry(
          SettingsSection::Accessibility, "accessibility", tr("settings.accessibility.mono-audio"),
          tr("settings.accessibility.mono-audio-description"), {},
          ToggleSetting{
              .checked = env.monoAudio.value_or(false),
              .enabled = env.monoAudio.has_value(),
              .id = "accessibility.mono_audio",
              .onChange =
                  [set = env.setMonoAudio](bool on, std::function<void()> done) {
                    set(on);
                    done();
                  },
          },
          "accessibility hearing deaf mono one ear stereo channels sound"
      ));
    }
    appendRow(entries, accessibilityRows, "flash_screen_on_alerts");
    if (env.openPage) {
      entries.push_back(makeEntry(
          SettingsSection::Accessibility, {}, tr("settings.accessibility.text-size"), {}, {},
          PageLinkSetting{
              .id = "accessibility.text_size",
              .value = tr("settings.accessibility.percent", "value",
                          std::to_string(std::lround(accessibilitySettings(cfg).textScale * 100.0F))),
              .open = [openPage = env.openPage] { openPage("appearance", "accessibility.text_scale"); },
          },
          "accessibility assistive font text size larger"
      ));
    }
    appendRow(entries, shellRows, "borders");
    entries.back().section = SettingsSection::WindowStyle;
    auto shadowRows = generateSchemaEntries(
        shadowSettingsSchema(), shadowSettings(cfg), {"shell", "shadow"}
    );
    appendRow(entries, shadowRows, "alpha");
  }

  void registry_detail::add_wallpaper_settings(RegistryContext& ctx) {
    using i18n::tr;
    const auto& cfg = ctx.cfg;
    const auto& env = ctx.env;
    auto& entries = ctx.entries;

    // Wallpaper
    if (env.compositorSettings != nullptr) {
      addCompositorEntries(entries, *env.compositorSettings, env.openDetail, env.openPage);
      // Accent Color: the theme's accent, presets that hold 4.5:1 under white text, the wallpaper's accent, or a
      // custom colour. A preset or custom colour is theme-overrides.toml [values.dark|light] accent.
      constexpr std::array<std::pair<std::string_view, std::uint32_t>, 8> kAccentPresets{{
          {"indigo", 0x6159f5},
          {"blue", 0x0a6cdb},
          {"teal", 0x00807a},
          {"green", 0x2b7d34},
          {"yellow", 0x8a6a00},
          {"orange", 0xb95000},
          {"red", 0xd1242f},
          {"pink", 0xc4307a},
      }};
      const std::string swatchKey = "settings.schema.andromeda.appearance-accent.swatches.";
      const AccentSource source = themeSettings(cfg).accentSource;
      SelectOption theme{.value = "theme", .label = tr(swatchKey + "theme")};
      if (Color color; tryParseHexColor(env.themeAccent, color)) {
        theme.preview.swatches.push_back(fixedColorSpec(color));
      }
      std::vector<SelectOption> options{std::move(theme)};
      bool preset = false;
      for (const auto& [name, rgb] : kAccentPresets) {
        const Color color = rgbHex(rgb);
        std::string value = StringUtils::toLower(formatRgbHex(color));
        const bool stored = value == env.customAccent;
        preset = preset || stored;
        // Indigo repeats the theme's circle (the light theme's is a shade darker): it shows only while it is the choice.
        if ((name == "indigo" || value == env.themeAccent) &&!(stored && source == AccentSource::Custom)) {
          continue;
        }
        options.push_back(SelectOption{
            .value = std::move(value),
            .label = tr(swatchKey + std::string(name)),
            .preview = {.swatches = {fixedColorSpec(color)}},
        });
      }
      SelectOption wallpaper{.value = "wallpaper", .label = tr(swatchKey + "wallpaper")};
      if (Color picked; tryParseHexColor(env.wallpaperAccent, picked)) {
        wallpaper.preview.swatches.push_back(fixedColorSpec(picked));
      }
      options.push_back(std::move(wallpaper));
      // The kept custom colour shows while another source does, so the user can return to it.
      SelectOption custom{.value = "custom", .label = tr(swatchKey + "custom")};
      if (Color chosen; !preset && tryParseHexColor(env.customAccent, chosen)) {
        custom.preview.swatches.push_back(fixedColorSpec(chosen));
      }
      options.push_back(std::move(custom));
      const std::string selected = source == AccentSource::Theme ? std::string("theme")
          : source == AccentSource::Wallpaper                   ? std::string("wallpaper")
          : preset                                              ? env.customAccent
                                                                : std::string("custom");
      SelectSetting select{std::move(options), selected};
      select.tiles = true;
      // A colour is the custom accent of both schemes; the theme and wallpaper picks keep it for a later custom pick.
      select.groupedCommit = [](std::string_view value, const std::vector<std::string>& sourcePath) {
        std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> writes;
        if (value == "theme" || value == "wallpaper") {
          writes.emplace_back(sourcePath, std::string(value));
          return writes;
        }
        const std::string root(ConfigService::kThemeOverridesRoot);
        writes.emplace_back(std::vector<std::string>{root, "dark", "accent"}, std::string(value));
        writes.emplace_back(std::vector<std::string>{root, "light", "accent"}, std::string(value));
        writes.emplace_back(sourcePath, std::string("custom"));
        return writes;
      };
      entries.push_back(makeEntry(
          SettingsSection::Appearance, "~colour", tr("settings.schema.andromeda.appearance-accent.label"),
          tr("settings.schema.andromeda.appearance-accent.description"), {"theme", "accent_source"},
          std::move(select), "accent color colour highlight tint wallpaper custom theme"
      ));
    }
    auto wallpaperRows = generateSchemaEntries(wallpaperSettingsSchema(), wallpaperSettings(cfg), {"wallpaper"});
    auto automationRows = generateSchemaEntries(
        wallpaperAutomationRowsSchema(), wallpaperSettings(cfg).automation, {"wallpaper", "automation"}
    );
    auto liveRows =
        generateSchemaEntries(wallpaperLiveRowsSchema(), wallpaperSettings(cfg).live, {"wallpaper", "live"});
    const auto fillLeavesSpace = [](const Config& c) {
      return wallpaperSettings(c).fillMode == WallpaperFillMode::Center
          || wallpaperSettings(c).fillMode == WallpaperFillMode::Fit;
    };
    const auto slideshowOn = SettingVisibility{[](const Config& c) { return wallpaperSettings(c).automation.enabled; }};
    const auto byTheSun = [](const Config& c) {
      return wallpaperSettings(c).automation.order == WallpaperAutomationConfig::Order::TimeOfDay;
    };
    const bool severalDisplays =
        std::ranges::count_if(env.availableOutputs, [](const SelectOption& o) { return !o.value.empty(); }) > 1;

    // The picture picker is drawn by the page; this row is how Search finds it.
    entries.push_back(makeEntry(
        SettingsSection::Wallpaper, "~picture", tr("settings.schema.wallpaper.picture.label"), {},
        {"wallpaper", "picture"}, ButtonSetting{}, "picture image photo background desktop folder browse"
    ));
    appendRow(entries, wallpaperRows, "enabled");
    appendRow(entries, wallpaperRows, "fill_mode");
    appendRow(entries, wallpaperRows, "fill_color");
    if (entries.back().path.back() == "fill_color") {
      entries.back().visibleWhen = fillLeavesSpace;
    }
    entries.push_back(makeEntry(
        SettingsSection::Wallpaper, "directories", tr("settings.schema.wallpaper.directory.label"),
        tr("settings.schema.wallpaper.directory.description"), {"wallpaper", "directory"},
        TextSetting{
            .value = wallpaperSettings(cfg).directory,
            .placeholder = FileUtils::defaultPicturesDirectory().string(),
            .browseMode = TextSettingBrowseMode::SelectFolder,
            .browseFileExtensions = {}
        },
        "folder path"
    ));
    appendGroup(entries, wallpaperRows, "directories");
    const std::vector<std::string> perDisplayFolders{"wallpaper", "per_monitor_directories"};
    if (const auto it = std::ranges::find(entries, perDisplayFolders, &SettingEntry::path);
        it != entries.end() && !severalDisplays) {
      it->visibleWhen = [](const Config& c) { return wallpaperSettings(c).perMonitorDirectories; };
    }
    for (const auto& outputOpt : env.availableOutputs) {
      const std::string& connector = outputOpt.value;
      if (connector.empty()) {
        continue;
      }
      const std::vector<std::string> root = {"wallpaper", "monitor", connector};
      auto monitorPath = [&](std::string key) {
        std::vector<std::string> p = root;
        p.push_back(std::move(key));
        return p;
      };
      constexpr SettingsSection section = SettingsSection::Wallpaper;
      const WallpaperMonitorOverride* ovr = nullptr;
      for (const auto& candidate : wallpaperSettings(cfg).monitorOverrides) {
        if (candidate.match == connector) {
          ovr = &candidate;
          break;
        }
      }
      auto perMonOn = SettingVisibility{[](const Config& c) { return wallpaperSettings(c).perMonitorDirectories; }};
      {
        auto e = makeEntry(
            section, "monitors", connector, tr("settings.schema.wallpaper.fill-color.label"), monitorPath("fill_color"),
            colorSpecPicker(
                ovr != nullptr ? ovr->fillColor : std::optional<ColorSpec>{}, true, tr("common.states.inherit")
            ),
            "monitor background solid color"
        );
        // With one display the page's own Fill Color is the same choice; a stored one stays reachable.
        if (severalDisplays || (ovr != nullptr && ovr->fillColor.has_value())) {
          e.visibleWhen = fillLeavesSpace;
        } else {
          e.visibleWhen = [](const Config&) { return false; };
        }
        entries.push_back(std::move(e));
      }
      {
        auto e = makeEntry(
            section, "monitors", connector, tr("settings.schema.wallpaper.monitor-directory.label"),
            monitorPath("directory"),
            TextSetting{
                .value = ovr != nullptr && ovr->directory.has_value() ? *ovr->directory : "",
                .placeholder = FileUtils::defaultPicturesDirectory().string(),
                .browseMode = TextSettingBrowseMode::SelectFolder,
                .browseFileExtensions = {}
            },
            "monitor folder"
        );
        e.visibleWhen = perMonOn;
        entries.push_back(std::move(e));
      }
      {
        auto e = makeEntry(
            section, "monitors", connector, tr("settings.schema.wallpaper.monitor-directory-light.label"),
            monitorPath("directory_light"),
            TextSetting{
                .value = ovr != nullptr && ovr->directoryLight.has_value() ? *ovr->directoryLight : "",
                .placeholder = tr("settings.schema.wallpaper.monitor-directory-light.placeholder"),
                .browseMode = TextSettingBrowseMode::SelectFolder,
                .browseFileExtensions = {}
            },
            "monitor light folder"
        );
        e.visibleWhen = perMonOn;
        entries.push_back(std::move(e));
      }
      {
        auto e = makeEntry(
            section, "monitors", connector, tr("settings.schema.wallpaper.monitor-directory-dark.label"),
            monitorPath("directory_dark"),
            TextSetting{
                .value = ovr != nullptr && ovr->directoryDark.has_value() ? *ovr->directoryDark : "",
                .placeholder = tr("settings.schema.wallpaper.monitor-directory-dark.placeholder"),
                .browseMode = TextSettingBrowseMode::SelectFolder,
                .browseFileExtensions = {}
            },
            "monitor dark folder"
        );
        e.visibleWhen = perMonOn;
        entries.push_back(std::move(e));
      }
    }
    {
      const std::string choice = transitionChoice(wallpaperSettings(cfg).transitions);
      std::vector<SelectOption> options{
          {std::string(kTransitionRandom), tr("settings.schema.wallpaper.transitions.random")}
      };
      for (const auto& opt : kWallpaperTransitions) {
        options.push_back(SelectOption{std::string(opt.key), tr(opt.labelKey)});
      }
      options.push_back({std::string(kTransitionNone), tr("settings.schema.wallpaper.transitions.none")});
      if (choice == kTransitionSeveral) {
        options.push_back({std::string(kTransitionSeveral), tr("settings.schema.wallpaper.transitions.several")});
      }
      SelectSetting select{std::move(options), choice};
      select.groupedCommit = [stored = wallpaperSettings(cfg).transitions](
                                 std::string_view value, const std::vector<std::string>& primaryPath
                             ) {
        return std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>{
            {primaryPath, transitionKeys(value, stored)}
        };
      };
      entries.push_back(makeEntry(
          SettingsSection::Wallpaper, "transition", tr("settings.schema.wallpaper.transitions.label"), {},
          {"wallpaper", "transition"}, std::move(select), "effects animation pool random"
      ));
    }
    appendGroup(entries, wallpaperRows, "transition");
    const auto livePlays = SettingVisibility{[](const Config& c) {
      return wallpaperSettings(c).live.play != WallpaperLiveConfig::Play::Never;
    }};
    for (const char* key : {"play", "pause_in_power_saver", "motion", "smoothness"}) {
      appendRow(entries, liveRows, key);
      if (entries.back().path.back() == key && std::string_view(key) != "play") {
        entries.back().visibleWhen = livePlays;
      }
    }
    appendRow(entries, automationRows, "enabled");
    {
      static constexpr std::array<double, 8> kIntervals{300, 600, 900, 1800, 3600, 10800, 43200, 86400};
      auto row = makeEntry(
          SettingsSection::Wallpaper, "automation", tr("settings.schema.wallpaper.automation-interval.label"), {},
          {"wallpaper", "automation", "interval_seconds"},
          durationSelect(kIntervals, wallpaperSettings(cfg).automation.intervalSeconds, 1, {}),
          "rotate slideshow interval"
      );
      row.visibleWhen = SettingVisibility{[byTheSun](const Config& c) {
        return wallpaperSettings(c).automation.enabled && !byTheSun(c);
      }};
      entries.push_back(std::move(row));
    }
    appendRow(entries, automationRows, "order");
    if (entries.back().path.back() == "order") {
      entries.back().visibleWhen = slideshowOn;
    }
    for (const auto& [part, picture] :
         {std::pair{"morning", &wallpaperSettings(cfg).automation.morning},
          std::pair{"day", &wallpaperSettings(cfg).automation.day},
          std::pair{"evening", &wallpaperSettings(cfg).automation.evening},
          std::pair{"night", &wallpaperSettings(cfg).automation.night}}) {
      auto row = makeEntry(
          SettingsSection::Wallpaper, "automation",
          tr(std::string("settings.schema.wallpaper.automation-") + part + ".label"), {},
          {"wallpaper", "automation", part},
          TextSetting{
              .value = *picture,
              .placeholder = tr("settings.schema.wallpaper.automation-part-placeholder"),
              .browseMode = TextSettingBrowseMode::OpenFile,
              .browseFileExtensions = {".png", ".jpg", ".jpeg", ".webp", ".jxl", ".bmp", ".heic", ".heif", ".avif"},
          },
          "time of day dynamic sun picture"
      );
      row.visibleWhen = SettingVisibility{[byTheSun](const Config& c) {
        return wallpaperSettings(c).automation.enabled && byTheSun(c);
      }};
      entries.push_back(std::move(row));
    }
  }

  namespace {
    // The Position row's extra choice, saved as `place`.
    constexpr std::string_view kInPanel = "panel";
  } // namespace

  void registry_detail::add_dock_settings(RegistryContext& ctx) {
    using i18n::tr;
    const auto& cfg = ctx.cfg;
    auto& entries = ctx.entries;

    // Dock and per-monitor dock pages share the same controls. Override pages display effective values while
    // writing to their own table, so untouched fields continue to inherit from the global dock.
    const auto addDockSettings = [&](const DockSettings& dock, std::vector<std::string> root,
                                     const std::optional<std::string>& monitorTable) {
      const auto path = [&root](std::string key) {
        auto result = root;
        result.push_back(std::move(key));
        return result;
      };
      const auto currentDock = [monitorTable](const Config& current) {
        const DockSettings& shared = dockSettings(current);
        if (monitorTable) {
          if (const auto* override = findDockMonitorOverride(shared, *monitorTable)) {
            return resolveDockMonitorOverride(shared, *override);
          }
        }
        return shared;
      };

      // In the panel the dock has the panel's size, hiding and marks: what sets those on its own row steps aside.
      const auto onOwnRow = [&entries, currentDock] {
        SettingVisibility shownBefore = std::move(entries.back().visibleWhen);
        entries.back().visibleWhen = [currentDock, shownBefore = std::move(shownBefore)](const Config& current) {
          return dock_panel::barShowing(currentDock(current), bars(current)) == nullptr
              && (!shownBefore || shownBefore(current));
        };
      };

      auto dockRows = generateSchemaEntries(dockSettingsSchema(), dock, root);
      for (auto& row : dockRows) {
        if (row.path.back() == "show_stacks") {
          row.visibleWhen = [currentDock](const Config& current) {
            return dock_panel::barShowing(currentDock(current), bars(current)) == nullptr;
          };
        }
      }
      appendRow(entries, dockRows, "enabled");
      appendRow(entries, dockRows, "active_monitor_only");
      appendRow(entries, dockRows, "hide");
      onOwnRow();
      appendGroup(entries, dockRows, "behavior");
      {
        SelectSetting indicator{
            {{.value = "none", .label = tr("settings.schema.dock.running-indicator.options.none")},
             {.value = "dots", .label = tr("settings.schema.dock.running-indicator.options.dots")},
             {.value = "bar", .label = tr("settings.schema.dock.running-indicator.options.bar")}},
            dock.showDots ? "dots" : dock.runningBar ? "bar" : "none"
        };
        indicator.segmented = true;
        const auto barPath = path("running_bar");
        indicator.groupedCommit = [barPath](std::string_view value, const std::vector<std::string>& dotsPath) {
          return std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>{
              {dotsPath, value == "dots"}, {barPath, value == "bar"}
          };
        };
        entries.push_back(makeEntry(
            SettingsSection::Dock, "dock-items", tr("settings.schema.dock.running-indicator.label"),
            tr("settings.schema.dock.running-indicator.description"), path("show_dots"), std::move(indicator),
            "running dots indicator bar open apps"
        ));
        entries.back().linkedPaths = {barPath};
        onOwnRow();
      }
      appendRow(entries, dockRows, "launcher_position");
      onOwnRow();
      const SettingVisibility dockLauncherEnabled = [currentDock](const Config& current) {
        const auto effective = currentDock(current);
        return effective.launcherPosition == DockLauncherPosition::Start
            || effective.launcherPosition == DockLauncherPosition::End;
      };
      appendRow(entries, dockRows, "launcher_icon");
      entries.back().visibleWhen = dockLauncherEnabled;
      onOwnRow();
      appendRow(entries, dockRows, "position");
      {
        auto& row = entries.back();
        auto& select = std::get<SelectSetting>(row.control);
        const bool inPanel = dock_panel::barShowing(dock, bars(cfg)) != nullptr;
        if (inPanel || std::ranges::any_of(bars(cfg), dock_panel::canHold)) {
          select.options.insert(
              select.options.begin(), {.value = std::string(kInPanel), .label = tr("settings.options.dock-place.panel")}
          );
        }
        if (inPanel) {
          select.selectedValue = kInPanel;
        }
        const auto placePath = path("place");
        select.groupedCommit = [placePath](std::string_view value, const std::vector<std::string>& edgePath) {
          std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> writes;
          if (value == kInPanel) {
            writes.emplace_back(placePath, std::string(enumToKey(kDockPlaces, DockPlace::Panel)));
          } else {
            writes.emplace_back(edgePath, std::string(value));
            writes.emplace_back(placePath, std::string(enumToKey(kDockPlaces, DockPlace::Edge)));
          }
          return writes;
        };
        row.linkedPaths = {placePath};
      }
      // The global row writes the theme value; a monitor override keeps its own icon_size.
      namespace schema = andromeda::config::schema;
      const auto themeOrMonitor = [&](std::string_view themeKey, std::string monitorKey) {
        return monitorTable ? path(std::move(monitorKey))
                            : std::vector<std::string>{std::string(ConfigService::kThemeOverridesRoot),
                                                       std::string(themeKey)};
      };
      entries.push_back(makeEntry(
          SettingsSection::Dock, "layout", tr("settings.schema.dock.icon-size.label"),
          tr("settings.schema.dock.icon-size.description"), themeOrMonitor("dock.icon", "icon_size"),
          monitorTable ? SliderSetting{dock.iconSize, *schema::kDockIconSizeRange.min, *schema::kDockIconSizeRange.max, 1, true}
                       : themeSlider("dock.icon", Tokens::componentDockIcon),
          "apps"
      ));
      onOwnRow();
      appendRow(entries, dockRows, "magnification");
      onOwnRow();
      appendRow(entries, dockRows, "magnification_scale");
      onOwnRow();
    };

    const DockSettings& shared = dockSettings(cfg);
    addDockSettings(shared, {"dock"}, std::nullopt);
    for (const auto& override : shared.monitorOverrides) {
      addDockSettings(
          resolveDockMonitorOverride(shared, override), {"dock", "monitor", override.tableName}, override.tableName
      );
    }
  }

  void registry_detail::add_panels_settings(RegistryContext& ctx) {
    using i18n::tr;
    const auto& cfg = ctx.cfg;
    auto& entries = ctx.entries;

    // Panels
    const auto& launcher = launcherSettings(cfg);
    const SettingVisibility launcherFull = [](const Config& c) {
      return launcherSettings(c).layout == LauncherLayout::Full;
    };
    const SettingVisibility launcherSimple = [](const Config& c) {
      return launcherSettings(c).layout == LauncherLayout::Simple;
    };
    auto launcherRows = generateSchemaEntries(launcherSettingsSchema(), launcher, {"shell", "launcher"});
    appendRow(entries, launcherRows, "layout");
    for (const auto* key : {"width", "default_view"}) {
      appendRow(entries, launcherRows, key);
      entries.back().visibleWhen = launcherFull;
    }
    appendRow(entries, launcherRows, "start_view");
    entries.back().visibleWhen = [](const Config& c) {
      return launcherSettings(c).layout == LauncherLayout::Start;
    };
    appendRow(entries, launcherRows, "categories");
    entries.back().visibleWhen = launcherSimple;
    appendRow(entries, launcherRows, "category_icons_only");
    entries.back().visibleWhen = [launcherSimple](const Config& c) {
      return launcherSimple(c) && launcherSettings(c).categories;
    };
    appendRow(entries, launcherRows, "show_icons");
    // The other looks have a grid of their own: Full for its apps, Start as one of its views.
    appendRow(entries, launcherRows, "app_grid");
    entries.back().visibleWhen = launcherSimple;
    for (auto& row : launcherRows) {
      if (row.path.back() == "sort_by_usage") {
        std::get<ToggleSetting>(row.control).enabled = launcher.trackUsage;
      }
    }
    appendGroup(entries, launcherRows, "behavior");
    appendGroup(entries, launcherRows, "history");
    appendRow(entries, launcherRows, "pinned");
    entries.push_back(makeEntry(
        SettingsSection::Launcher, "short-names", tr("settings.schema.panels.launcher-nicknames.label"),
        tr("settings.schema.panels.launcher-nicknames.description"), {"shell", "launcher", "nicknames"},
        StringMapSetting{
            .entries = launcher.nicknames,
            .keyPlaceholder = tr("settings.widgets.map-placeholders.nickname"),
            .valuePlaceholder = "Applications:/usr/share/applications/org.gimp.GIMP.desktop",
        },
        "launcher nickname alias short name keyword"
    ));
    entries.push_back(makeEntry(
        SettingsSection::Launcher, "short-names", tr("settings.schema.panels.launcher-quicklinks.label"),
        tr("settings.schema.panels.launcher-quicklinks.description"), {"shell", "launcher", "quicklinks"},
        StringMapSetting{
            .entries = launcher.quicklinks,
            .keyPlaceholder = tr("settings.widgets.map-placeholders.nickname"),
            .valuePlaceholder = "https://github.com/search?q={query}",
        },
        "launcher quicklink web address bookmark search engine site keyword"
    ));
    for (const auto& provider : kLauncherProviderSettings) {
      const auto it = std::ranges::find(launcher.providers, provider.name, &LauncherProviderConfig::name);
      const LauncherProviderConfig* stored = it != launcher.providers.end() ? &*it : nullptr;

      const bool global =
          stored != nullptr ? stored->global.value_or(provider.globalByDefault) : provider.globalByDefault;

      const std::string globalKey = std::format("settings.schema.panels.launcher-global-{}", provider.name);

      entries.push_back(makeEntry(
          SettingsSection::Launcher, "providers", tr(globalKey + ".label"), tr(globalKey + ".description"),
          {"shell", "launcher", "providers", std::string(provider.name), "global"}, ToggleSetting{global},
          std::format("launcher {} global search unprefixed", provider.name)
      ));
    }
  }

  void registry_detail::add_controlcenter_settings(RegistryContext& ctx) {
    using i18n::tr;
    const auto& cfg = ctx.cfg;
    auto& entries = ctx.entries;

    // Control Center
    auto controlCenterRows =
        generateSchemaEntries(controlCenterSettingsSchema(), controlCenterSettings(cfg), {"control_center"});
    appendGroup(entries, controlCenterRows, "layout");
    appendGroup(entries, controlCenterRows, "navigation");
    appendGroup(entries, controlCenterRows, "home");
    appendGroup(entries, controlCenterRows, "panel-look");
  }

  void registry_detail::add_desktop_settings(RegistryContext& ctx) {
    using i18n::tr;
    const auto& cfg = ctx.cfg;
    const auto& env = ctx.env;
    auto& entries = ctx.entries;

    // Desktop
    auto desktopWidgetRows = generateSchemaEntries(
        widgets::desktopWidgetsSchema(), cfg.features.get<DesktopWidgetsConfig>(), {"desktop_widgets"}
    );
    appendGroup(entries, desktopWidgetRows, "widgets");
    auto desktopIconRows =
        generateSchemaEntries(desktopIconsSettingsSchema(), desktopIconsSettings(cfg), {"desktop_icons"});
    appendGroup(entries, desktopIconRows, "icons");
    auto keyboardRows = generateSchemaEntries(
        onScreenKeyboardSettingsSchema(), onScreenKeyboardSettings(cfg), {"on_screen_keyboard"}
    );
    const std::size_t firstKeyboardRow = entries.size();
    appendGroup(entries, keyboardRows, "on-screen-keyboard");
    if (env.compositorSettings != nullptr) {
      const std::string key = shortcutFor(*env.compositorSettings, "shell:on-screen-keyboard-toggle");
      if (!key.empty()) {
        entries[firstKeyboardRow].subtitle = tr("settings.accessibility.screen-keyboard-key", "key", key);
      }
    }
    // A bar that the user took the button off has nothing to show or hide.
    if (std::ranges::any_of(bars(cfg), [&cfg](const BarConfig& bar) {
          return barHas(cfg, {"bar", bar.name, "end"}, "on_screen_keyboard");
        })) {
      const auto& widgets = cfg.features.get<BarWidgets>().byName;
      const auto widget = widgets.find("on_screen_keyboard");
      SelectSetting button = plainSelect(
          {{"touch", "settings.widgets.options.touch-screen"}, {"always", "settings.widgets.options.always"}},
          widget != widgets.end() ? widget->second.getString("show", "touch") : "touch"
      );
      button.segmented = true;
      entries.push_back(makeEntry(
          SettingsSection::Desktop, "on-screen-keyboard", tr("settings.accessibility.screen-keyboard-button"), {},
          {"widget", "on_screen_keyboard", "show"}, std::move(button),
          "on-screen keyboard button system bar touch screen always"
      ));
    }
    // Off, the rows under the switch have nothing to change.
    for (std::size_t i = firstKeyboardRow + 1; i < entries.size(); ++i) {
      entries[i].visibleWhen = [](const Config& conf) { return onScreenKeyboardSettings(conf).enabled; };
    }

    // On Andromeda the compositor owns hot corners; the shell's were moved to it (HotCorners::migrateToCompositor).
    if (env.compositorSettings == nullptr) {
      const HotCornersConfig& hotCorners = hotCornersSettings(cfg);
      auto hotCornerRows = generateSchemaEntries(hotCornersSettingsSchema(), hotCorners, {"hot_corners"});
      appendRow(entries, hotCornerRows, "enabled");
      appendRow(entries, hotCornerRows, "delay_ms");
      entries.back().visibleWhen = [](const Config& conf) { return hotCornersSettings(conf).enabled; };

      auto hotCornerActionSelect = [](const std::string& current) {
        return plainSelect(
            {{"none", "settings.options.hot-corners.none"},
             {"launcher", "settings.options.hot-corners.launcher"},
             {"control_center", "settings.options.hot-corners.control-center"},
             {"window_switcher", "settings.options.hot-corners.window-switcher"},
             {"command", "settings.options.hot-corners.command"}},
            current
        );
      };

      auto addCornerEntry = [&](const std::string& key, const std::string& labelKey, const std::string& currentAction,
                                const std::string& currentCommand) {
        SettingEntry e = makeEntry(
            SettingsSection::Windows, "hot-corners", tr(labelKey + ".label"), tr(labelKey + ".description"),
            {"hot_corners", key, "action"}, hotCornerActionSelect(currentAction), "hot corners " + key
        );
        e.visibleWhen = [](const Config& conf) { return hotCornersSettings(conf).enabled; };
        entries.push_back(std::move(e));

        SettingEntry c = makeEntry(
            SettingsSection::Windows, "hot-corners", tr(labelKey + "-command.label"),
            tr(labelKey + "-command.description"), {"hot_corners", key, "command"},
            TextSetting{.value = currentCommand, .placeholder = "Run command..."}, "hot corners command execute " + key
        );
        c.visibleWhen = [key](const Config& conf) {
          const HotCornersConfig& current = hotCornersSettings(conf);
          if (!current.enabled) {
            return false;
          }
          const HotCornersConfig::Corner* corner = nullptr;
          if (key == "top_left") {
            corner = &current.topLeft;
          } else if (key == "top_right") {
            corner = &current.topRight;
          } else if (key == "bottom_left") {
            corner = &current.bottomLeft;
          } else if (key == "bottom_right") {
            corner = &current.bottomRight;
          }
          return corner != nullptr && corner->action == "command";
        };
        entries.push_back(std::move(c));
      };

      addCornerEntry(
          "top_left", "settings.schema.desktop.hot-corners-top-left", hotCorners.topLeft.action,
          hotCorners.topLeft.command
      );
      addCornerEntry(
          "top_right", "settings.schema.desktop.hot-corners-top-right", hotCorners.topRight.action,
          hotCorners.topRight.command
      );
      addCornerEntry(
          "bottom_left", "settings.schema.desktop.hot-corners-bottom-left", hotCorners.bottomLeft.action,
          hotCorners.bottomLeft.command
      );
      addCornerEntry(
          "bottom_right", "settings.schema.desktop.hot-corners-bottom-right", hotCorners.bottomRight.action,
          hotCorners.bottomRight.command
      );
    }
  }

} // namespace settings
