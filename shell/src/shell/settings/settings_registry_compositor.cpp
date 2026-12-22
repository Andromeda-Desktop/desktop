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
                           SettingControl control, std::string tags, bool advanced = false) {
        const std::string labelKey = compositorLabelKey(key);
        entries.push_back(makeEntry(
            section, std::string(group), tr(labelKey + ".label"), tr(labelKey + ".description"), compositorSettingPath(key),
            std::move(control), std::move(tags), advanced
        ));
      };
      const auto toggle = [&](SettingsSection section, std::string_view group, std::string_view key, std::string tags,
                              bool advanced = false) {
        add(section, group, key, ToggleSetting{isOn(key)}, std::move(tags), advanced);
      };
      const auto slider = [&](SettingsSection section, std::string_view group, std::string_view key, double min,
                              double max, double step, bool integer, std::string tags, bool advanced = false) {
        add(section, group, key, SliderSetting(compositorNumber(compositor, key), min, max, step, integer),
            std::move(tags), advanced);
      };
      const auto stepper = [&](SettingsSection section, std::string_view group, std::string_view key, int min, int max,
                               int step, std::string suffix, std::string tags, bool advanced = false) {
        add(section, group, key,
            StepperSetting{
                .value = static_cast<int>(compositorNumber(compositor, key)),
                .minValue = min,
                .maxValue = max,
                .step = step,
                .valueSuffix = std::move(suffix),
            },
            std::move(tags), advanced);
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
      // Window corner and glass saturation are theme values: their rows write theme-overrides.toml.
      const auto themeRow = [&](SettingsSection section, std::string_view group, std::string_view compositorKey,
                                std::string_view themeKey, SliderSetting slider, std::string tags, bool advanced) {
        const std::string labelKey = compositorLabelKey(compositorKey);
        entries.push_back(makeEntry(
            section, std::string(group), tr(labelKey + ".label"), tr(labelKey + ".description"),
            {std::string(ConfigService::kThemeOverridesRoot), std::string(themeKey)}, std::move(slider),
            std::move(tags), advanced
        ));
      };
      themeRow(
          WindowStyle, "window-borders", "appearance.corner_radius", "corner.window",
          themeSlider("corner.window", Tokens::componentWindowRadius), "window rounded corners", false
      );
      stepper(
          WindowStyle, "window-borders", "appearance.outer_border_width", 0, 100, 1, "px", "window outer border", true
      );
      toggle(WindowStyle, "window-shadow", "appearance.shadow.enabled", "window drop shadow");
      if (isOn("appearance.shadow.enabled")) {
        slider(WindowStyle, "window-shadow", "appearance.shadow.softness", 0, 200, 1, true, "window shadow blur size");
        stepper(
            WindowStyle, "window-shadow", "appearance.shadow.offset_x", -200, 200, 1, "px", "window shadow offset", true
        );
        stepper(
            WindowStyle, "window-shadow", "appearance.shadow.offset_y", -200, 200, 1, "px", "window shadow offset", true
        );
      }
      toggle(WindowStyle, "window-blur", "appearance.blur.enabled", "window background blur transparency");
      if (isOn("appearance.blur.enabled")) {
        slider(WindowStyle, "window-blur", "appearance.blur.radius", 0, 100, 1, true, "blur strength radius");
        slider(WindowStyle, "window-blur", "appearance.blur.passes", 0, 8, 1, true, "blur quality passes");
        toggle(WindowStyle, "window-blur", "appearance.blur.optimized", "blur optimized performance", true);
        slider(WindowStyle, "window-blur", "appearance.blur.noise", 0.0, 1.0, 0.01, false, "blur noise grain", true);
        slider(
            WindowStyle, "window-blur", "appearance.blur.brightness", 0.0, 2.0, 0.05, false, "blur brightness", true
        );
        slider(WindowStyle, "window-blur", "appearance.blur.contrast", 0.0, 2.0, 0.05, false, "blur contrast", true);
        // The row edits the shown scheme's key.
        const bool light = compositor.value("appearance.scheme") == "light";
        themeRow(
            WindowStyle, "window-blur", "appearance.blur.saturation",
            light ? "glass.saturation_light" : "glass.saturation_dark",
            themeSlider(
                light ? "glass.saturation_light" : "glass.saturation_dark",
                light ? Tokens::blurLightSaturation : Tokens::blurSaturation, 0.05F, false
            ),
            "blur saturation", true
        );
      }
      toggle(WindowStyle, "window-decorations", "appearance.prefer_no_csd", "client side decorations title bar csd");
      slider(
          WindowStyle, "window-decorations", "appearance.drag_opacity", 0.0, 1.0, 0.05, false,
          "window drag move opacity transparency"
      );
      toggle(WindowStyle, "window-decorations", "appearance.opaque_fullscreen", "fullscreen opaque transparency", true);

      toggle(TextScale, "accessibility", "appearance.increase_contrast", "accessibility high contrast visually impaired");
      toggle(
          Appearance, "glass", "appearance.reduce_transparency",
          "accessibility reduce transparency glass solid opaque"
      );
      if (!isOn("appearance.reduce_transparency")) {
        choice(
            Appearance, "glass", "appearance.glass_style", {"clear", "liquid", "tinted", "frosted"}, true,
            "glass style frosted liquid clear tinted lens material"
        );
        const std::string style = compositor.value("appearance.glass_style");
        if (style == "liquid" || style == "clear") {
          if (style == "liquid") {
            slider(
                Appearance, "glass", "appearance.liquid_tint", 0.0, 1.0, 0.05, false,
                "liquid glass tint clear tinted transparency material opacity"
            );
          }
          slider(
              Appearance, "glass", "appearance.liquid", 0.0, 1.0, 0.05, false,
              "liquid glass lens refraction bend highlight rim shine"
          );
          if (style == "liquid") {
            slider(
                Appearance, "glass", "appearance.liquid_blur", 0.0, 1.0, 0.05, false,
                "liquid glass blur backdrop"
            );
          }
        } else if (style == "frosted") {
          slider(
              Appearance, "glass", "appearance.glass", 0.0, 1.0, 0.05, false,
              "glass tint clear tinted frosted transparency material opacity"
          );
          slider(
              Appearance, "glass", "appearance.frost", 0.0, 1.0, 0.05, false,
              "glass blur frost frosted backdrop"
          );
        }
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

      if (isOn("animation.enabled")) {
        stepper(Motion, "window-motion", "animation.duration_ms", 1, 10000, 25, "ms", "animation duration speed");
        toggle(Motion, "window-motion", "animation.windows_in.enabled", "window open animation");
        if (isOn("animation.windows_in.enabled")) {
          choice(
              Motion, "window-motion", "animation.windows_in.style", {"popin", "zoom", "slide", "fade", "none"}, false,
              "window open animation style"
          );
        }
        toggle(Motion, "window-motion", "animation.windows_out.enabled", "window close animation");
        if (isOn("animation.windows_out.enabled")) {
          choice(
              Motion, "window-motion", "animation.windows_out.style", {"fade", "slide", "popin", "zoom"}, false,
              "window close animation style"
          );
        }
        toggle(Motion, "window-motion", "animation.windows_move.enabled", "window move resize animation");
        toggle(Motion, "window-motion", "animation.workspaces.enabled", "workspace switch animation");
        toggle(Motion, "window-motion", "animation.overview.enabled", "overview animation");
        toggle(Motion, "window-motion", "animation.scratchpad.enabled", "scratchpad animation");
        toggle(Motion, "window-motion", "animation.border.enabled", "border focus color animation");
        toggle(Motion, "window-motion", "animation.layers.enabled", "panel layer surface animation", true);
      }
      toggle(Motion, "dim-unfocused", "animation.dim_unfocused.enabled", "dim inactive unfocused windows");
      if (isOn("animation.dim_unfocused.enabled")) {
        slider(Motion, "dim-unfocused", "animation.dim_unfocused.dim", 0.0, 1.0, 0.05, false, "dim amount");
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
        toggle(Layout, "window-layout", "layout.scrolling.center_underfull_strip", "center columns");
      } else if (mode == "dwindle") {
        toggle(Layout, "window-layout", "layout.dwindle.preserve_split", "split direction");
      } else if (mode == "master") {
        choice(Layout, "window-layout", "layout.master.position", {"left", "right", "center"}, true, "master stack position");
        slider(Layout, "window-layout", "layout.master.default_width_fraction", 0.1, 0.9, 0.05, false, "master width ratio");
        toggle(Layout, "window-layout", "layout.master.new_on_top", "new window stack order");
        toggle(Layout, "window-layout", "layout.master.new_becomes_master", "new window master");
      }
      toggle(Layout, "workspaces", "workspaces.back_and_forth", "workspace back and forth previous");
      toggle(Layout, "workspaces", "workspaces.empty_above", "workspace empty");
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

      const std::string overviewStyle = compositor.value("overview.style");
      choice(
          Overview, "overview", "overview.style", {"spaces", "taskview", "strip"}, false,
          "overview style spaces task view strip mission control expose"
      );
      choice(Overview, "overview", "overview.titles", {"hover", "always"}, true, "overview window titles names");
      if (overviewStyle == "strip") {
        slider(Overview, "overview", "overview.zoom", 0.1, 0.75, 0.05, false, "overview zoom scale size");
      }
      toggle(Overview, "overview", "overview.background_blur", "overview blur wallpaper");
      toggle(Overview, "overview", "overview.workspace_wallpaper", "overview wallpaper preview");

      choice(Windows, "focus", "input.focus.follows_mouse", {"off", "sloppy", "always"}, true, "focus follows mouse hover pointer");
      if (mode == "floating" && compositor.value("input.focus.follows_mouse") != "off") {
        toggle(Windows, "focus", "input.focus.follows_mouse_floating", "focus follows mouse hover pointer free floating");
      }
      toggle(Windows, "focus", "input.cursor.follows_focus", "cursor warp follows focus");
      if (mode == "floating" && isOn("input.cursor.follows_focus")) {
        toggle(Windows, "focus", "input.cursor.follows_focus_floating", "cursor warp follows focus free floating");
      }
      toggle(Windows, "focus", "general.focus_on_activate", "focus activation request urgent");
      toggle(Power, "background-apps", "general.optimize_background_apps", "optimize background apps priority efficiency cores battery");
      toggle(Power, "background-apps", "general.freeze_background_apps", "freeze background services battery energy");
      toggle(Power, "background-apps", "general.freeze_hidden_apps", "freeze hidden apps power saver battery energy");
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
        toggle(Windows, "hot-corners", prefix + ".enabled", "hot corner screen edge pointer " + std::string(corner));
        if (!isOn(prefix + ".enabled")) {
          continue;
        }
        const std::string actionKey = prefix + ".action";
        const std::string current = compositor.value(actionKey);
        std::vector<SelectOption> options;
        for (const auto& [value, id] : kCornerActions) {
          options.push_back(
              SelectOption{std::string(value), tr("settings.schema.andromeda.hot-corner-actions." + std::string(id))}
          );
        }
        if (!current.empty()
            && std::ranges::none_of(kCornerActions, [&](const auto& a) { return a.first == current; })) {
          options.push_back(SelectOption{current, current});
        }
        add(Windows, "hot-corners", actionKey, SelectSetting{std::move(options), current}, "hot corner action");
        stepper(Windows, "hot-corners", prefix + ".delay_ms", 0, 10000, 50, "ms", "hot corner delay");
      }

      // The compositor draws the black rounded screen corners above every surface, glass included.
      entries.push_back(makeEntry(
          Desktop, "screen-corners", tr("settings.schema.desktop.screen-corners-enabled.label"),
          tr("settings.schema.desktop.screen-corners-enabled.description"),
          compositorSettingPath("screen_corners.enabled"), ToggleSetting{isOn("screen_corners.enabled")},
          "screen corners rounded"
      ));
      entries.push_back(makeEntry(
          Desktop, "screen-corners", tr("settings.schema.desktop.screen-corners-size.label"),
          tr("settings.schema.desktop.screen-corners-size.description"),
          compositorSettingPath("screen_corners.size"),
          SliderSetting(compositorNumber(compositor, "screen_corners.size"), 1, 100, 1, true),
          "screen corners radius"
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
