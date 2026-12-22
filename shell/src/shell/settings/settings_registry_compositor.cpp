#include "shell/settings/settings_registry_internal.h"
#include "config/app_icon_settings.h"
#include "config/config_service.h"
#include "design_tokens.h"

#include "config/config_types.h"
#include "config/schema/config_schema.h"
#include "config/schema/ranges.h"
#include "core/files/directory_scanner.h"
#include "core/log.h"
#include "core/process/process.h"
#include "i18n/i18n.h"
#include "launcher/panel_catalog.h"
#include "pipewire/sound_player.h"
#include "protocols/glass_material.h"
#include "shell/bar/widget_gesture.h"
#include "shell/bar/widget_gesture_defaults.h"
#include "shell/control_center/control_center_panel.h"
#include "shell/control_center/shortcut_registry.h"
#include "shell/settings/color_spec_picker.h"
#include "shell/settings/font_weight_catalog.h"
#include "shell/wallpaper/wallpaper_paths.h"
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

  namespace registry_detail {

    constexpr std::string_view kCompositorPathRoot = "andromeda";

    // "appearance.blur.radius" -> "settings.schema.andromeda.appearance-blur-radius"
    std::string compositorLabelKey(std::string_view key) {
      std::string id(key);
      std::ranges::replace(id, '.', '-');
      std::ranges::replace(id, '_', '-');
      return "settings.schema.andromeda." + id;
    }

    double compositorNumber(const SettingsControl& compositor, std::string_view key) {
      const std::string text = compositor.value(key);
      double value = 0.0;
      std::from_chars(text.data(), text.data() + text.size(), value);
      return value;
    }

    // Compositor settings, shown only once the compositor's settings manager has reported them. Options that only
    // apply in one mode (a layout's own options, blur strength with blur off) are left out until they apply; the
    // registry rebuilds whenever the compositor reports a change.
    void addCompositorEntries(
        std::vector<SettingEntry>& entries, const SettingsControl& compositor,
        const std::function<void(std::string)>& openDetail
    ) {
      using i18n::tr;
      const auto isOn = [&](std::string_view key) { return compositor.value(key) == "true"; };
      const auto add = [&](SettingsSection section, std::string_view group, std::string_view key,
                           SettingControl control, std::string tags) {
        const std::string labelKey = compositorLabelKey(key);
        entries.push_back(makeEntry(
            section, std::string(group), tr(labelKey + ".label"), tr(labelKey + ".description"), compositorSettingPath(key),
            std::move(control), std::move(tags)
        ));
      };
      const auto toggle = [&](SettingsSection section, std::string_view group, std::string_view key, std::string tags) {
        add(section, group, key, ToggleSetting{isOn(key)}, std::move(tags));
      };
      const auto slider = [&](SettingsSection section, std::string_view group, std::string_view key, double min,
                              double max, double step, bool integer, std::string tags) {
        add(section, group, key, SliderSetting(compositorNumber(compositor, key), min, max, step, integer),
            std::move(tags));
      };
      const auto stepper = [&](SettingsSection section, std::string_view group, std::string_view key, int min, int max,
                               int step, std::string suffix, std::string tags) {
        add(section, group, key,
            StepperSetting{
                .value = static_cast<int>(compositorNumber(compositor, key)),
                .minValue = min,
                .maxValue = max,
                .step = step,
                .valueSuffix = std::move(suffix),
            },
            std::move(tags));
      };
      const auto choice = [&](SettingsSection section, std::string_view group, std::string_view key,
                              std::initializer_list<std::string_view> values, bool segmented, std::string tags) {
        const std::string labelKey = compositorLabelKey(key);
        std::vector<SelectOption> options;
        for (const std::string_view value : values) {
          std::string optionId(value);
          std::ranges::replace(optionId, '_', '-');
          options.push_back(SelectOption{std::string(value), tr(labelKey + ".options." + optionId)});
        }
        SelectSetting select{std::move(options), compositor.value(key)};
        select.segmented = segmented;
        add(section, group, key, std::move(select), std::move(tags));
      };

      using enum SettingsSection;
      stepper(WindowStyle, "window-borders", "appearance.border_width", 0, 100, 1, "px", "window border width outline");
      // The window corner is a theme value: its row writes theme-overrides.toml.
      const std::string cornerLabel = compositorLabelKey("appearance.corner_radius");
      entries.push_back(makeEntry(
          WindowStyle, "window-borders", tr(cornerLabel + ".label"), tr(cornerLabel + ".description"),
          {std::string(ConfigService::kThemeOverridesRoot), "corner.window"},
          themeSlider("corner.window", Tokens::componentWindowRadius), "window rounded corners"
      ));
      toggle(WindowStyle, "window-shadow", "appearance.shadow.enabled", "window drop shadow");

      toggle(TextScale, "accessibility", "appearance.increase_contrast", "accessibility high contrast visually impaired");
      toggle(TextScale, "accessibility", "appearance.reduce_transparency", "reduce transparency glass solid opaque");
      if (!isOn("appearance.reduce_transparency")) {
        // App windows have their own glass keys on their own scale. One slider writes both, and its default is both
        // keys' default.
        const auto withWindowKey = [&entries](std::string_view key, double shellDefault, double windowDefault) {
          const auto path = compositorSettingPath(key);
          entries.back().linkedPaths = {path};
          std::get<SliderSetting>(entries.back().control).linkedCommit = [=](double v) {
            const double window = v <= shellDefault
                ? v / shellDefault * windowDefault
                : windowDefault + (v - shellDefault) / (1.0 - shellDefault) * (1.0 - windowDefault);
            return std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>{{path, window}};
          };
        };
        const glass::Settings defaults;
        slider(Appearance, "glass", "appearance.liquid_tint", 0.0, 1.0, 0.05, false,
               "liquid glass tint clearer darker window opacity transparency");
        withWindowKey("appearance.glass", defaults.liquidTint, defaults.tint);
        slider(Appearance, "glass", "appearance.liquid_blur", 0.0, 1.0, 0.025, false,
               "glass blur backdrop soft strong window frost");
        withWindowKey("appearance.frost", defaults.liquidBlur, defaults.frost);
        toggle(Appearance, "glass", "appearance.edge_reflection", "glass edge reflection glow highlight rim shine pointer");
      }
      toggle(Motion, "motion", "appearance.reduce_motion", "accessibility reduce motion animations");
      // Captioned as the shell rows they replace: the compositor runs every animation on the desktop.
      entries.push_back(makeEntry(
          Motion, "motion", tr("settings.schema.appearance.animations.label"),
          tr("settings.schema.appearance.animations.description"), compositorSettingPath("animation.enabled"),
          ToggleSetting{isOn("animation.enabled")}, "motion animations window compositor"
      ));
      entries.push_back(makeEntry(
          Motion, "motion", tr("settings.schema.appearance.animation-speed.label"),
          tr("settings.schema.appearance.animation-speed.description"), compositorSettingPath("animation.speed"),
          SliderSetting(compositorNumber(compositor, "animation.speed"), 0.05, 4.0, 0.05, false),
          "motion animation speed"
      ));

      toggle(Windows, "focus", "animation.dim_unfocused.enabled", "dim inactive unfocused windows");
      if (isOn("animation.dim_unfocused.enabled")) {
        slider(Windows, "focus", "animation.dim_unfocused.dim", 0.0, 1.0, 0.05, false, "dim amount");
      }

      const std::string mode = compositor.value("layout.mode");
      choice(
          Layout, "window-layout", "layout.mode", {"floating", "scrolling", "dwindle", "master"}, false,
          "window arrangement free floating scrolling split tiling main stack master layout mode"
      );
      stepper(Layout, "window-layout", "layout.gap", 0, 500, 1, "px", "gaps spacing between windows");
      choice(Layout, "window-layout", "appearance.title_bar.mode", {"auto", "on", "off"}, true, "title bar titlebar decorations window header");
      choice(Layout, "window-layout", "appearance.title_bar.style", {"andromeda", "macos", "windows"}, true, "title bar style buttons macos windows");
      choice(Layout, "window-layout", "appearance.title_bar.button_position", {"left", "right"}, true, "title bar buttons close minimize side left right");
      if (mode == "floating") {
        toggle(Layout, "window-layout", "input.window_snapping", "snap tile half quarter edge drag");
        toggle(Layout, "window-layout", "input.snap_layouts_hover", "snap layouts flyout maximize button hover zones");
        toggle(Layout, "window-layout", "input.snap_groups", "snap groups assist restore raise together");
      } else if (mode == "scrolling") {
        choice(
            Layout, "window-layout", "layout.scrolling.center_focused", {"never", "always", "on_overflow"}, false,
            "center focused column"
        );
      }
      // Per-Workspace Arrangement (ST2): the compositor reports one "workspace.<N>.layout.mode" per slot in use.
      std::size_t slots = 0;
      std::size_t custom = 0;
      for (const auto& [key, setting] : compositor.settings()) {
        if (key.starts_with("workspace.") && key.ends_with(".layout.mode")) {
          ++slots;
          custom += compositor.value(key).empty() ? 0 : 1;
        }
      }
      if (slots > 0 && openDetail) {
        const std::string title = tr("settings.windows.per-workspace");
        entries.push_back(makeEntry(
            Layout, "workspaces", title,
            custom == 0 ? tr("settings.windows.per-workspace-none")
                        : i18n::trp("settings.windows.per-workspace-custom", static_cast<long>(custom)),
            {std::string(kCompositorPathRoot), "workspaces", "per-workspace"},
            ButtonSetting{
                .label = tr("settings.windows.per-workspace-button"),
                .action = [openDetail, title] { openDetail("workspaces:" + title); },
            },
            "workspace arrangement layout per workspace different mode"
        ));
      }

      choice(
          Overview, "overview", "overview.style", {"spaces", "taskview", "strip"}, false,
          "overview style spaces task view strip mission control expose"
      );

      choice(Windows, "focus", "input.focus.follows_mouse", {"off", "sloppy", "always"}, true, "focus follows mouse hover pointer");
      {
        // One choice over the three switches: "save" is their defaults, "pause" also stops idle background services.
        const std::string labelKey = "settings.schema.andromeda.background-apps";
        const std::string current = isOn("general.freeze_background_apps") ? "pause"
            : isOn("general.optimize_background_apps") || isOn("general.freeze_hidden_apps") ? "save"
                                                                                            : "normal";
        SelectSetting select{
            {{.value = "normal", .label = tr(labelKey + ".options.normal")},
             {.value = "save", .label = tr(labelKey + ".options.save")},
             {.value = "pause", .label = tr(labelKey + ".options.pause")}},
            current
        };
        const auto hidden = compositorSettingPath("general.freeze_hidden_apps");
        const auto idle = compositorSettingPath("general.freeze_background_apps");
        select.groupedCommit = [hidden, idle](std::string_view value, const std::vector<std::string>& optimize) {
          return std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>{
              {optimize, value != "normal"}, {hidden, value != "normal"}, {idle, value == "pause"}
          };
        };
        entries.push_back(makeEntry(
            Power, "background-apps", tr(labelKey + ".label"), tr(labelKey + ".description"),
            compositorSettingPath("general.optimize_background_apps"), std::move(select),
            "optimize freeze pause background hidden apps priority efficiency cores battery energy"
        ));
        entries.back().linkedPaths = {hidden, idle};
      }
      toggle(System, "diagnostics", "general.developer_diagnostics", "developer diagnostics freeze stall report debug trace");

      choice(Shortcuts, "modifier", "general.mod_key", {"Super", "Alt", "Ctrl", "Shift"}, true, "mod key modifier");

      // Hot corners run a compositor action; the shell's own panels are reached through shell: actions.
      constexpr std::array<std::pair<std::string_view, std::string_view>, 4> kCornerActions{{
          {"shell:panel-toggle launcher", "launcher"},
          {"shell:panel-toggle control-center", "control-center"},
          {"shell:window-switcher", "window-switcher"},
          {"overview-toggle", "overview"},
      }};
      for (const std::string_view corner : {"top_left", "top_right", "bottom_left", "bottom_right"}) {
        const std::string prefix = "hot_corners." + std::string(corner);
        const std::string actionKey = prefix + ".action";
        const std::string current = isOn(prefix + ".enabled") ? compositor.value(actionKey) : std::string{};
        std::vector<SelectOption> options{
            SelectOption{std::string{}, tr("settings.schema.andromeda.hot-corner-actions.none")}
        };
        for (const auto& [value, id] : kCornerActions) {
          options.push_back(
              SelectOption{std::string(value), tr("settings.schema.andromeda.hot-corner-actions." + std::string(id))}
          );
        }
        if (!current.empty()
            && std::ranges::none_of(kCornerActions, [&](const auto& a) { return a.first == current; })) {
          options.push_back(SelectOption{current, current});
        }
        SelectSetting select{std::move(options), current};
        const auto enabled = compositorSettingPath(prefix + ".enabled");
        select.groupedCommit = [enabled](std::string_view value, const std::vector<std::string>& action) {
          std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> writes{{enabled, !value.empty()}};
          if (!value.empty()) {
            writes.emplace_back(action, std::string(value));
          }
          return writes;
        };
        add(Windows, "hot-corners", actionKey, std::move(select),
            "hot corner screen edge pointer action " + std::string(corner));
        entries.back().linkedPaths = {enabled};
      }

      // The compositor draws the black rounded screen corners above every surface, glass included.
      entries.push_back(makeEntry(
          Desktop, "screen-corners", tr("settings.schema.desktop.screen-corners-enabled.label"),
          tr("settings.schema.desktop.screen-corners-enabled.description"),
          compositorSettingPath("screen_corners.enabled"), ToggleSetting{isOn("screen_corners.enabled")},
          "screen corners rounded"
      ));
    }

  } // namespace registry_detail

  std::string compositorSettingText(const ConfigOverrideValue& value) {
    return std::visit(
        []<typename T>(const T& v) -> std::string {
          if constexpr (std::is_same_v<T, bool>) {
            return v ? "true" : "false";
          } else if constexpr (std::is_same_v<T, std::int64_t> || std::is_same_v<T, double>) {
            return std::format("{}", v);
          } else if constexpr (std::is_same_v<T, std::string>) {
            return v;
          } else {
            return {};
          }
        },
        value
    );
  }

  std::optional<std::string> compositorSettingKey(const std::vector<std::string>& path) {
    if (path.size() < 2 || path.front() != kCompositorPathRoot) {
      return std::nullopt;
    }
    return StringUtils::join(std::vector<std::string>(path.begin() + 1, path.end()), ".");
  }

  std::vector<std::string> compositorSettingPath(std::string_view key) {
    std::vector<std::string> path{std::string(kCompositorPathRoot)};
    for (const auto part : std::views::split(key, '.')) {
      path.emplace_back(std::string_view(part));
    }
    return path;
  }

} // namespace settings
