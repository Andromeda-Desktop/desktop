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
#include "shell/settings/settings_content_common.h"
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

    // A delay in ms as a menu in seconds; a value set elsewhere joins the choices.
    SelectSetting delaySelect(const SettingsControl& compositor, std::string_view key, std::initializer_list<int> choices) {
      const int current = static_cast<int>(compositorNumber(compositor, key));
      std::vector<int> delays(choices);
      if (!std::ranges::contains(delays, current)) {
        delays.insert(std::ranges::upper_bound(delays, current), current);
      }
      std::vector<SelectOption> options;
      for (const int ms : delays) {
        options.push_back(SelectOption{
            std::to_string(ms), i18n::tr("settings.accessibility.seconds", "value", std::format("{}", ms / 1000.0))
        });
      }
      SelectSetting select{std::move(options), std::to_string(current)};
      select.valueType = SelectValueType::Integer;
      return select;
    }

    // The Accessibility pages' rows: each only when the compositor reports the setting it changes.
    void addAccessibilityEntries(
        std::vector<SettingEntry>& entries, const SettingsControl& compositor,
        const std::function<void(std::string, std::string)>& openPage
    ) {
      using i18n::tr;
      using enum SettingsSection;
      const auto has = [&](std::string_view key) { return compositor.settings().contains(std::string(key)); };
      const auto isOn = [&](std::string_view key) { return compositor.value(key) == "true"; };
      const auto add = [&](SettingsSection section, std::string_view key, SettingControl control, std::string tags) {
        if (!has(key)) {
          return false;
        }
        const std::string labelKey = compositorLabelKey(key);
        entries.push_back(makeEntry(
            section, {}, tr(labelKey + ".label"), tr(labelKey + ".description"), compositorSettingPath(key),
            std::move(control), "accessibility assistive " + tags
        ));
        return true;
      };
      const auto toggle = [&](SettingsSection section, std::string_view key, std::string tags) {
        return add(section, key, ToggleSetting{isOn(key)}, std::move(tags));
      };
      const auto withDelay = [&](std::string_view key, std::initializer_list<int> choices) {
        const std::string delayKey = std::string(key) + "_delay";
        if (!has(delayKey)) {
          return;
        }
        SettingEntry& entry = entries.back();
        entry.aside = AsideSetting{compositorSettingPath(delayKey), delaySelect(compositor, delayKey, choices)};
        entry.linkedPaths = {entry.aside->path};
      };

      if (toggle(KeyboardHelp, "input.accessibility.sticky_keys", "sticky keys modifiers one hand")) {
        std::vector<std::string> on;
        for (const std::string_view key :
             {"input.accessibility.sticky_keys", "input.accessibility.slow_keys", "input.accessibility.bounce_keys",
              "input.accessibility.mouse_keys"}) {
          if (isOn(key)) {
            on.push_back(tr(compositorLabelKey(key) + ".label"));
          }
        }
        if (openPage) {
          entries.push_back(makeEntry(
              Accessibility, {}, tr("settings.accessibility.keyboard"), {}, {},
              PageLinkSetting{
                  .id = "accessibility.keyboard_help",
                  .value = on.empty() ? tr("settings.accessibility.off") : StringUtils::join(on, ", "),
                  .open = [openPage] { openPage("accessibility-keyboard", {}); },
              },
              "accessibility assistive sticky slow bounce mouse keys"
          ));
        }
      }
      if (toggle(KeyboardHelp, "input.accessibility.slow_keys", "slow keys hold delay")) {
        withDelay("input.accessibility.slow_keys", {100, 200, 300, 500, 750, 1000, 1500, 2000});
      }
      if (toggle(KeyboardHelp, "input.accessibility.bounce_keys", "bounce keys repeated presses tremor")) {
        withDelay("input.accessibility.bounce_keys", {50, 100, 200, 300, 500, 750, 1000});
      }
      toggle(KeyboardHelp, "input.accessibility.mouse_keys", "mouse keys number pad keypad pointer");
      SliderSetting speed(compositorNumber(compositor, "input.accessibility.mouse_keys_speed"), 0.1, 1.0, 0.05, false);
      speed.showValue = false;
      add(KeyboardHelp, "input.accessibility.mouse_keys_speed", std::move(speed), "mouse keys pointer speed");
      toggle(KeyboardHelp, "input.accessibility.accessibility_shortcuts", "shift gestures sticky slow keys shortcut");

      if (constexpr std::string_view kReader = "input.accessibility.screen_reader"; has(kReader)) {
        const std::string labelKey = compositorLabelKey(kReader);
        const bool installed = process::commandExists("orca");
        const std::string key = shortcutFor(compositor, "screen-reader-toggle");
        entries.push_back(makeEntry(
            Accessibility, {}, tr(labelKey + ".label"),
            !installed      ? tr(labelKey + ".description-missing")
                : key.empty() ? tr(labelKey + ".description")
                              : tr(labelKey + ".description-key", "key", key),
            compositorSettingPath(kReader), ToggleSetting{.checked = isOn(kReader), .enabled = installed},
            "accessibility assistive screen reader orca blind speak voiceover"
        ));
      }
      toggle(Accessibility, "input.accessibility.large_text", "large text under the pointer magnify words low vision");

      if (toggle(HoverClick, "input.accessibility.hover_click", "hover to click dwell pointer")) {
        if (openPage) {
          entries.push_back(makeEntry(
              Accessibility, {}, tr("settings.accessibility.hover-click"), {}, {},
              PageLinkSetting{
                  .id = "accessibility.hover_to_click",
                  .value = tr(isOn("input.accessibility.hover_click") ? "settings.accessibility.on"
                                                                      : "settings.accessibility.off"),
                  .open = [openPage] { openPage("hover-click", {}); },
              },
              "accessibility assistive dwell hover click"
          ));
        }
        if (has("input.accessibility.hover_click_delay")) {
          add(HoverClick, "input.accessibility.hover_click_delay",
              delaySelect(compositor, "input.accessibility.hover_click_delay",
                          {400, 600, 800, 1000, 1200, 1500, 2000, 2500, 3000}),
              "dwell hover click delay");
        }
      }

      if (toggle(Zoom, "input.accessibility.zoom", "zoom magnifier magnify low vision")) {
        if (openPage) {
          const double level = compositorNumber(compositor, "input.accessibility.zoom_level");
          entries.push_back(makeEntry(
              Accessibility, {}, tr("settings.accessibility.zoom"), {}, {},
              PageLinkSetting{
                  .id = "accessibility.zoom",
                  .value = isOn("input.accessibility.zoom")
                      ? formatSliderText(level, false, std::string(kTimesSuffix))
                      : tr("settings.accessibility.off"),
                  .open = [openPage] { openPage("accessibility-zoom", {}); },
              },
              "accessibility assistive zoom magnifier lens"
          ));
        }
        const auto choice = [&](std::string_view key, std::initializer_list<std::string_view> values, bool segmented,
                                std::string tags) {
          std::vector<SelectOption> options;
          for (const std::string_view value : values) {
            options.push_back(
                SelectOption{std::string(value), tr(compositorLabelKey(key) + ".options." + std::string(value))}
            );
          }
          SelectSetting select{std::move(options), compositor.value(key)};
          select.segmented = segmented;
          add(Zoom, key, std::move(select), std::move(tags));
        };
        choice("input.accessibility.zoom_style", {"full", "lens"}, true, "zoom full screen lens");
        SliderSetting level(compositorNumber(compositor, "input.accessibility.zoom_level"), 1.25, 15.0, 0.25, false);
        level.stepRatio = 1.25; // the step of the zoom shortcuts
        level.valueSuffix = kTimesSuffix;
        add(Zoom, "input.accessibility.zoom_level", std::move(level), "zoom level magnification");
        choice(
            "input.accessibility.zoom_pointer", {"centred", "edge", "proportional"}, false, "zoom follow pointer"
        );
        toggle(Zoom, "input.accessibility.zoom_follow_caret", "zoom follow text cursor caret typing");
        toggle(Zoom, "input.accessibility.zoom_follow_focus", "zoom follow keyboard focus");
      }

      if (has("input.cursor.size") && openPage) {
        entries.push_back(makeEntry(
            Accessibility, {}, tr("settings.accessibility.pointer-size"), {}, {},
            PageLinkSetting{
                .id = "accessibility.pointer_size",
                .value = tr("settings.accessibility.pixels", "value", compositor.value("input.cursor.size")),
                .open = [openPage] { openPage("mouse", {}); },
            },
            "accessibility assistive cursor pointer size large"
        ));
      }
    }

    // Compositor settings, shown only once the compositor's settings manager has reported them. Options that only
    // apply in one mode (a layout's own options, blur strength with blur off) are left out until they apply; the
    // registry rebuilds whenever the compositor reports a change.
    void addCompositorEntries(
        std::vector<SettingEntry>& entries, const SettingsControl& compositor,
        const std::function<void(std::string)>& openDetail,
        const std::function<void(std::string, std::string)>& openPage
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
        slider(Appearance, "glass", "appearance.glass_tint", 0.0, 1.0, 0.05, false,
               "desktop glass tint clear frosted opacity transparency");
        slider(Appearance, "glass", "appearance.glass_blur", 0.0, 1.0, 0.025, false,
               "desktop glass blur backdrop soft strong frost");
        slider(Appearance, "glass", "appearance.glass_lens", 0.0, 1.0, 0.05, false,
               "glass lens refraction bend subtle strong");
        toggle(Appearance, "glass", "appearance.edge_reflection", "glass edge reflection glow highlight rim shine pointer");
        if (isOn("appearance.edge_reflection")) {
          slider(Appearance, "glass", "appearance.edge_reflection_strength", 0.0, 1.0, 0.05, false,
                 "glass edge reflection intensity brightness strength highlight rim shine");
        }
        slider(Appearance, "window-glass", "appearance.window_glass_tint", 0.0, 1.0, 0.05, false,
               "window glass tint clear solid opacity transparency");
        slider(Appearance, "window-glass", "appearance.window_glass_blur", 0.0, 1.0, 0.025, false,
               "window glass blur backdrop soft strong frost");
      }
      if (compositor.canTurnTouchOff()) {
        toggle(Input, "~touchscreen", "input.touch.enabled", "touch finger disable turn off");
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
          Overview, "overview", "overview.style", {"spaces", "taskview", "strip", "deck"}, false,
          "overview style spaces task view strip deck carousel 3d perspective mission control expose"
      );

      choice(Windows, "focus", "input.focus.follows_mouse", {"off", "sloppy", "always"}, true, "focus follows mouse hover pointer");
      if (mode == "floating" && compositor.value("input.focus.follows_mouse") != "off") {
        toggle(Windows, "focus", "input.focus.follows_mouse_floating", "focus follows mouse hover pointer free floating");
      }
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

      addAccessibilityEntries(entries, compositor, openPage);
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
