// Desktop Layout picks replayed as Settings commits them: a snapshot of the current config, then the pick's writes
// and clears in one commit (SettingsWindow::mutateSettingOverrides). Every sequence of up to three picks must leave
// the bar a pure function of the last pick, so a pick applies in one tap and leaving the Windows or macOS row gives
// the user's own bar back.

#include "async_file_wait.h"
#include "bar/bar_settings.h"
#include "bar/bar_widget_config.h"
#include "compositors/settings_writes.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "launcher/launcher_settings.h"
#include "shell/desktop_layout/desktop_layout.h"
#include "shell/panel/panel_settings.h"
#include "shell/settings/settings_registry.h"
#include "util/file_utils.h"
#include "tests/test_main.h"

#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <array>
#include <map>
#include <ranges>
#include <print>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

  int g_failures = 0;

  void expect(bool condition, const std::string& message) {
    if (!condition) {
      std::println(stderr, "desktop_layout_switch: FAIL: {}", message);
      ++g_failures;
    }
  }

  void writeFile(const std::filesystem::path& path, std::string_view content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::trunc);
    out << content;
  }

  // A fresh state dir: the last instance's queued override and state writes land first, or they recreate it.
  void resetState(const std::filesystem::path& root) {
    expect(waitWritesLanded(), "state writes landed");
    removeTree(root / "state");
  }

  std::string join(const std::vector<std::string>& names) {
    std::string out;
    for (const std::string& name : names) {
      out += name + ",";
    }
    return out;
  }

  std::string widgetSetting(const Config& cfg, const std::string& widget, const std::string& key) {
    const auto& widgets = cfg.features.get<BarWidgets>().byName;
    const auto it = widgets.find(widget);
    if (it == widgets.end()) {
      return "-";
    }
    const auto value = it->second.settings.find(key);
    if (value == it->second.settings.end()) {
      return "-";
    }
    if (const auto* b = std::get_if<bool>(&value->second)) {
      return *b ? "true" : "false";
    }
    if (const auto* text = std::get_if<std::string>(&value->second)) {
      return *text;
    }
    if (const auto* count = std::get_if<std::int64_t>(&value->second)) {
      return std::to_string(*count);
    }
    return "?";
  }

  std::string barState(const Config& cfg) {
    const BarConfig& bar = bars(cfg).front();
    return std::format(
        "islands={} position={} dock={} thickness={} margin_ends={} margin_edge={} padding={} padding_end={} "
        "spacing={} start=[{}] center=[{}] end=[{}] blur={} shadow={} border={} solid={} groups={} "
        "capsule_thickness={} capsule_radius={} battery_label={} launcher_glyph={} tray_slots={} launcher_layout={} launcher_position={} panel_gap={} "
        "stats={} at_rest={}",
        bar.islands, bar.position, dockSettings(cfg).enabled, bar.thickness, bar.marginEnds, bar.marginEdge,
        bar.padding, bar.paddingEnd, bar.widgetSpacing, join(bar.startWidgets), join(bar.centerWidgets),
        join(bar.endWidgets), bar.compositorBlur, bar.shadow, bar.borderWidth,
        bar.solidOpacity ? std::format("{}", *bar.solidOpacity) : std::string("-"), bar.widgetCapsuleGroups.size(),
        bar.capsuleThickness, bar.widgetCapsuleRadius ? std::format("{}", *bar.widgetCapsuleRadius) : std::string("-"),
        widgetSetting(cfg, "status_battery", "show_label"), widgetSetting(cfg, "launcher_button", "glyph"),
        widgetSetting(cfg, "tray", "bar_slots"), static_cast<int>(launcherSettings(cfg).layout),
        panelSettings(cfg).launcherPosition, panelSettings(cfg).floatingOffset,
        widgetSetting(cfg, "stats", "enabled"), widgetSetting(cfg, "live_capsules", "show_at_rest")
    );
  }

  std::string glassState(const std::map<std::string, std::string>& compositor) {
    const auto get = [&](const std::string& key) -> std::string {
      const auto it = compositor.find(key);
      return it != compositor.end() ? it->second : std::string("-");
    };
    return std::format("{}/{}", get("appearance.glass_tint"), get("appearance.window_glass_tint"));
  }

  // Settings › Desktop Layout: compositor keys go over IPC, so only the shell's own keys reach the config here.
  void pick(ConfigService& config, std::string_view preset, std::map<std::string, std::string>& compositor) {
    desktop_layout::Snapshot now =
        desktop_layout::snapshot(config.config(), nullptr, config.hasStash(desktop_layout::kGlassStash),
                                 config.hasStash(desktop_layout::kBarStash));
    for (const std::string_view key : {"appearance.glass_tint", "appearance.window_glass_tint"}) {
      if (const auto it = compositor.find(std::string(key)); it != compositor.end()) {
        now.glass.emplace_back(it->first, it->second);
      }
    }
    std::vector<desktop_layout::Write> writes;
    std::vector<std::pair<std::string, std::string>> compositorWrites;
    for (auto& write : desktop_layout::writes(preset, now)) {
      if (const auto key = settings::compositorSettingKey(write.first)) {
        compositorWrites.emplace_back(*key, settings::compositorSettingText(write.second));
      } else {
        writes.push_back(std::move(write));
      }
    }
    std::vector<desktop_layout::Path> clears;
    std::vector<std::string> compositorClears;
    for (auto& path : desktop_layout::clears(preset, now)) {
      if (const auto key = settings::compositorSettingKey(path)) {
        compositorClears.push_back(*key);
      } else {
        clears.push_back(std::move(path));
      }
    }
    const auto stashes = desktop_layout::stash(preset, now);
    std::vector<std::pair<std::string, std::string>> restored;
    for (const OverrideStash& s : stashes) {
      if (s.op == OverrideStash::Op::Restore) {
        std::ranges::move(desktop_layout::restoredCompositor(config, s), std::back_inserter(restored));
      }
    }
    bool changed = false;
    expect(config.mutateOverrides(writes, clears, &changed, stashes), std::format("{} commit", preset));
    for (const std::string& key : compositorClears) {
      compositor.erase(key);
    }
    std::ranges::move(restored, std::back_inserter(compositorWrites));
    for (const auto& [key, value] : compositorWrites) {
      if (value.empty()) {
        compositor.erase(key);
      } else {
        compositor.insert_or_assign(key, value);
      }
    }
  }

} // namespace

TEST_MAIN(desktop_layout_switch) {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("andromeda-desktop-layout-switch-" + std::to_string(::getpid()));
  removeTree(root);
  writeFile(root / "config" / "andromeda" / "shell" / "config.toml", "[bar.default]\n");
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);

  // The user's own bar, set in Settings before any layout pick.
  const std::vector<desktop_layout::Write> own{
      {{"bar", "default", "end"}, std::vector<std::string>{"tray", "battery", "notifications"}},
      {{"bar", "default", "widget_spacing"}, std::int64_t{13}},
      {{"bar", "default", "margin_ends"}, std::int64_t{12}},
  };

  std::map<std::string, std::string> expected;
  {
    for (const std::string_view preset : desktop_layout::kPresets) {
      resetState(root);
      ConfigService config;
      std::map<std::string, std::string> compositor;
      expect(config.setOverrides(own), "own bar writes");
      pick(config, preset, compositor);
      expected[std::string(preset)] = barState(config.config());

      // Each pick reads back as its layout. An Andromeda setup saved with its overview from before the Deck keeps that
      // overview and still reads as Andromeda; another layout with the Deck in it is the user's own.
      const auto named = [&] {
        return desktop_layout::named(config.config(), [&](std::string_view key) {
          return compositor[std::string(key)];
        });
      };
      expect(named() == preset, std::format("{} reads back as {}", preset, named()));
      const std::string overview = compositor["overview.style"];
      const std::string want = preset == "andromeda" ? "deck"
          : preset == "windows"                      ? "taskview"
          : preset == "tiling"                       ? "strip"
                                                     : "spaces";
      expect(overview == want, std::format("{} sets the overview to {}, not {}", preset, overview, want));
      compositor["overview.style"] = preset == "andromeda" ? "spaces" : "deck";
      const std::string_view after = preset == "andromeda" ? preset : desktop_layout::kCustom;
      expect(named() == after, std::format("{} with {} reads as {}", preset, compositor["overview.style"], named()));
    }
  }

  // Only the menu bar goes without pills: no numbers, and a capsule only while something runs (user, 2026-12-28).
  for (const std::string_view preset : desktop_layout::kPresets) {
    const bool plain = expected[std::string(preset)].ends_with(" stats=false at_rest=false");
    expect(plain == (preset == "macos"), std::format("pills of {}: {}", preset, expected[std::string(preset)]));
  }

  const auto& presets = desktop_layout::kPresets;
  // `edits`: every macOS or Windows bar is changed by the user before the next pick, and still gives way whole.
  for (const std::string_view a : presets) {
    for (const std::string_view b : presets) {
      for (const auto& [c, edits] : std::views::cartesian_product(presets, std::array{false, true})) {
        resetState(root);
        ConfigService config;
        std::map<std::string, std::string> compositor{
            {"appearance.glass_tint", "0.3"},
            {"appearance.window_glass_tint", "0.35"},
        };
        expect(config.setOverrides(own), "own bar writes");
        std::string history;
        for (const std::string_view preset : {a, b, c}) {
          pick(config, preset, compositor);
          history += std::string(history.empty() ? "" : " > ") + std::string(preset);
          const std::string got = barState(config.config());
          expect(
              got == expected[std::string(preset)],
              std::format("after {}\n  got  {}\n  want {}", history, got, expected[std::string(preset)])
          );
          const std::string wantGlass = preset == "windows" ? "0.92/0.84" : "0.3/0.35";
          if (edits && (preset == "macos" || preset == "windows")) {
            expect(
                config.setOverrides({
                    {{"bar", "default", "start"}, std::vector<std::string>{"workspaces"}},
                    {{"bar", "default", "end"}, std::vector<std::string>{"tray", "clock"}},
                    {{"bar", "default", "thickness"}, std::int64_t{40}},
                }),
                "changed row"
            );
            history += " (changed)";
          }
          const std::string gotGlass = glassState(compositor);
          expect(
              gotGlass == wantGlass,
              std::format("after {} glass\n  got  {}\n  want {}", history, gotGlass, wantGlass)
          );
          expect(
              !config.hasOverride({"andromeda", "appearance", "glass_tint"})
                  && !config.hasOverride({"andromeda", "appearance", "window_glass_tint"}),
              std::format("after {} outside paths stayed out of overrides", history)
          );
        }
      }
    }
  }

  // A user with no own glass: leaving Windows leaves both keys absent.
  for (const std::string_view preset : presets) {
    if (preset == "windows") {
      continue;
    }
    resetState(root);
    ConfigService config;
    std::map<std::string, std::string> compositor;
    expect(config.setOverrides(own), "own bar writes");
    pick(config, "windows", compositor);
    expect(glassState(compositor) == "0.92/0.84", "no own glass: windows sets 0.92/0.84");
    pick(config, preset, compositor);
    expect(
        !compositor.contains("appearance.glass_tint") && !compositor.contains("appearance.window_glass_tint"),
        std::format("no own glass: windows > {} clears both keys", preset)
    );
  }

  // Own glass saved under the old style keys comes back as the sliders that look the same.
  {
    resetState(root);
    ConfigService config;
    std::map<std::string, std::string> compositor;
    expect(config.setOverrides(own), "own bar writes");
    pick(config, "windows", compositor);
    const OverrideStash saved{
        .op = OverrideStash::Op::Save,
        .owner = std::string(desktop_layout::kGlassStash),
        .outside = {
            {settings::compositorSettingPath("appearance.glass_style"), "clear"},
            {settings::compositorSettingPath("appearance.glass"), "0.2"},
        },
    };
    expect(config.mutateOverrides({}, {}, nullptr, std::vector<OverrideStash>{saved}), "old saved glass");
    pick(config, "andromeda", compositor);
    expect(
        glassState(compositor) == "0/0.2",
        std::format("old saved glass: windows > andromeda got {}", glassState(compositor))
    );
    expect(compositor["appearance.glass_blur"] == "0.5", "old saved glass: desktop blur comes back");
    expect(compositor["appearance.window_glass_blur"] == "0.1", "old saved glass: window blur comes back");
  }

  // Windows entered under the old keys with no glass of its own left an empty stash, and a blur that leaving takes back.
  // Entered now, only the tints are the layout's: a blur set while in Windows stays.
  for (const bool old : {true, false}) {
    resetState(root);
    std::map<std::string, std::string> compositor;
    {
      ConfigService config;
      expect(config.setOverrides(own), "own bar writes");
      pick(config, "windows", compositor);
      if (old) {
        const OverrideStash saved{.op = OverrideStash::Op::Save, .owner = std::string(desktop_layout::kGlassStash)};
        expect(config.mutateOverrides({}, {}, nullptr, std::vector<OverrideStash>{saved}), "old empty stash");
      }
      const std::filesystem::path state = FileUtils::stateDir();
      expect(waitFileWritten(state / "overrides.toml") && waitFileWritten(state / "state.toml"), "stash landed");
    }
    ConfigService config;
    compositor.insert_or_assign("appearance.glass_blur", "0.8");
    compositor.insert_or_assign("appearance.window_glass_blur", "0.9");
    pick(config, "andromeda", compositor);
    expect(glassState(compositor) == "-/-", std::format("empty stash (old {}): tints cleared", old));
    expect(
        compositor.contains("appearance.glass_blur") != old
            && compositor.contains("appearance.window_glass_blur") != old,
        std::format("empty stash (old {}): blur", old)
    );
  }

  // Only one glass key customized: leaving Windows restores that key and leaves the other absent.
  {
    resetState(root);
    ConfigService config;
    std::map<std::string, std::string> compositor{{"appearance.glass_tint", "0.3"}};
    expect(config.setOverrides(own), "own bar writes");
    pick(config, "windows", compositor);
    expect(glassState(compositor) == "0.92/0.84", "partial own glass: windows sets 0.92/0.84");
    pick(config, "andromeda", compositor);
    expect(
        glassState(compositor) == "0.3/-",
        std::format("partial own glass: windows > andromeda got {}", glassState(compositor))
    );
  }

  // A taskbar the user changed still gives the own glass back, and a second Windows pick does not take it over.
  for (const std::string_view preset : presets) {
    resetState(root);
    ConfigService config;
    std::map<std::string, std::string> compositor{
        {"appearance.glass_tint", "0.3"}, {"appearance.window_glass_tint", "0.35"}
    };
    pick(config, "windows", compositor);
    expect(
        config.setOverrides({{{"bar", "default", "end"}, std::vector<std::string>{"tray", "windows_clock"}}}),
        "changed taskbar"
    );
    pick(config, preset, compositor);
    if (preset == "windows") {
      expect(glassState(compositor) == "0.92/0.84", "changed taskbar > windows keeps 0.92/0.84");
      pick(config, "andromeda", compositor);
    }
    expect(
        glassState(compositor) == "0.3/0.35",
        std::format("changed taskbar > {} got {}", preset, glassState(compositor))
    );
  }

  // A Windows bar saved before the row gained task_view is still the Windows layout, and picks from it stay pure.
  for (const std::string_view preset : presets) {
    resetState(root);
    ConfigService config;
    std::map<std::string, std::string> compositor;
    expect(config.setOverrides(own), "own bar writes");
    pick(config, "windows", compositor);
    expect(
        config.setOverrides({{{"bar", "default", "center"}, std::vector<std::string>{"start", "windows_taskbar"}}}),
        "old windows row"
    );
    pick(config, preset, compositor);
    const std::string got = barState(config.config());
    expect(
        got == expected[std::string(preset)],
        std::format("old windows > {}\n  got  {}\n  want {}", preset, got, expected[std::string(preset)])
    );
  }

  // The config migrations leave a bar with a changed status group without the tools group and the live capsules: it is
  // still its layout, and picks from it stay pure.
  const std::vector<std::pair<std::string_view, std::vector<std::string>>> withoutTools{
      {"windows",
       {"tray", "island_divider", "group:status", "control_center_button", "island_divider", "windows_clock",
        "notifications", "show_desktop"}},
      {"macos", {"tray", "group:status", "launcher_button", "control_center_button", "macos_clock", "notifications"}},
  };
  for (const auto& [from, end] : withoutTools) {
    for (const std::string_view preset : presets) {
      resetState(root);
      ConfigService config;
      std::map<std::string, std::string> compositor;
      expect(config.setOverrides(own), "own bar writes");
      pick(config, from, compositor);
      expect(config.setOverrides({{{"bar", "default", "end"}, end}}), "row without tools");
      pick(config, preset, compositor);
      const std::string got = barState(config.config());
      expect(
          got == expected[std::string(preset)],
          std::format("{} without tools > {}\n  got  {}\n  want {}", from, preset, got, expected[std::string(preset)])
      );
    }
  }

  // Bars saved with the v1 rows still read as their preset: every pick from them clears the row like from v2.
  const std::vector<std::pair<std::string_view, desktop_layout::Write>> v1Rows{
      {"windows", {{"bar", "default", "start"}, std::vector<std::string>{}}},
      {"windows", {{"bar", "default", "center"}, std::vector<std::string>{"start", "task_view", "windows_taskbar"}}},
      {"windows",
       {{"bar", "default", "end"},
        std::vector<std::string>{"tray", "group:status", "windows_clock", "notifications", "show_desktop"}}},
      {"macos", {{"bar", "default", "end"}, std::vector<std::string>{"group:status", "macos_clock", "notifications"}}},
  };
  for (const std::string_view from : {"windows", "macos"}) {
    for (const std::string_view preset : presets) {
      resetState(root);
      ConfigService config;
      std::map<std::string, std::string> compositor;
      expect(config.setOverrides(own), "own bar writes");
      pick(config, from, compositor);
      std::vector<desktop_layout::Write> v1;
      for (const auto& [name, write] : v1Rows) {
        if (name == from) {
          v1.push_back(write);
        }
      }
      expect(config.setOverrides(v1), std::format("v1 {} row", from));
      pick(config, preset, compositor);
      const std::string got = barState(config.config());
      expect(
          got == expected[std::string(preset)],
          std::format("v1 {} > {}\n  got  {}\n  want {}", from, preset, got, expected[std::string(preset)])
      );
    }
  }

  removeTree(root);
  if (g_failures == 0) {
    std::println("desktop_layout_switch: ok");
  }
  return g_failures == 0 ? 0 : 1;
}
