// Changes settings from the real search sheet with keys, through the real config: a switch, a level kept and put back,
// a choice and the default, and typed values of a command. LAUNCHER_SHEET_SHOTS=dir also writes each step there as raw RGBA (name-WxH.rgba).
#include "async_file_wait.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "dock/dock_settings.h"
#include "i18n/i18n_service.h"
#include "launcher/command_provider.h"
#include "launcher/launcher_settings.h"
#include "launcher/quicklink_provider.h"
#include "shell/settings/settings_provider.h"
#include "render/core/renderer.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "shell/launcher/launcher_panel.h"
#include "shell/panel/panel_manager.h"
#include "tests/launcher_panel_test_access.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/input.h"
#include "ui/palette.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <thread>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

class LauncherPanelTestAccess::SettingRows {
public:
  static void type(LauncherPanel& panel, const std::string& text) {
    panel.m_ui.input->setValue(text);
    panel.onInputChanged(text);
    panel.refreshResults();
  }
  static void select(LauncherPanel& panel, std::string_view id) {
    const auto it = std::ranges::find(panel.m_results, id, &LauncherResult::id);
    if (it == panel.m_results.end()) {
      std::fprintf(stderr, "no result %s\n", std::string(id).c_str());
    }
    TEST_CHECK(it != panel.m_results.end());
    panel.selectResult(static_cast<std::size_t>(it - panel.m_results.begin()), true);
  }
  static const LauncherControl& control(const LauncherPanel& panel) {
    const auto& control = panel.m_results.at(panel.m_selectedIndex).control;
    TEST_CHECK(control.has_value());
    return *control;
  }
  static void enter(LauncherPanel& panel) { panel.activateSelected(); }
  static bool actionsOpen(const LauncherPanel& panel) { return panel.m_actions.open; }
  static std::string currentAction(const LauncherPanel& panel) {
    return panel.m_actions.shown.at(panel.m_actions.current).title;
  }
  static void filter(LauncherPanel& panel, const std::string& text) {
    panel.m_ui.input->setValue(text);
    panel.filterActions(text);
  }
  static std::size_t shown(const LauncherPanel& panel) { return panel.m_actions.shown.size(); }
  static std::string firstId(const LauncherPanel& panel) { return panel.m_results.at(panel.m_selectedIndex).id; }
  static std::string text(const LauncherPanel& panel) { return panel.m_ui.input->value(); }
  static std::size_t results(const LauncherPanel& panel) { return panel.m_results.size(); }
};
using Access = LauncherPanelTestAccess::SettingRows;

TEST_MAIN(launcher_setting_rows) {
  i18n::Service::instance().init("en");
  const auto dir = std::filesystem::temp_directory_path() / std::format("launcher-rows-{}", getpid());
  std::filesystem::create_directories(dir / "config");
  setenv("XDG_CONFIG_HOME", (dir / "config").c_str(), 1);
  setenv("XDG_STATE_HOME", (dir / "state").c_str(), 1);
  setenv("XDG_CACHE_HOME", (dir / "cache").c_str(), 1);

  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  context.setTextFontFamily("Inter");
  setPalette(tokenPalette(false));
  constexpr float kScale = 2.0F;
  ScaledRenderer renderer(context, kScale);

  {
    ConfigService config;
    PanelManager manager;
    LauncherPanel panel(&config, nullptr, nullptr);
    std::vector<std::string> failed;
    bool refuse = false;
    panel.addProvider(std::make_unique<SettingsProvider>(manager, config, SettingsProvider::Hooks{
        .environment = {},
        .write =
            [&](settings::SettingWrite write) {
              TEST_CHECK(settings::takeCompositorWrites(write, config).empty());
              bool changed = false;
              return !refuse && config.mutateOverrides(write.values, write.clears, &changed, write.stashes);
            },
        .failed = [&](const std::string& title) { failed.push_back(title); },
    }));
    std::vector<std::string> ran;
    panel.addProvider(std::make_unique<CommandProvider>(CommandProvider::Hooks{
        .run =
            [&ran](const std::string& action) {
              ran.push_back(action);
              return true;
            },
        .level = [](std::string_view) { return CommandProvider::Level{.value = 65.0}; },
        .compositor = {},
        .failed = {},
    }));
    panel.addProvider(std::make_unique<QuicklinkProvider>(&config, ActivationTokenRequest{}));
    config.addReloadCallback(kEverySetting, [&panel] { panel.syncUsageOrderingState(); }, "launcher-usage");

    RenderTarget target;
    target.createOffscreen(context);
    const char* shots = std::getenv("LAUNCHER_SHEET_SHOTS");
    panel.create();
    panel.onOpen("");
    const auto draw = [&](const char* name) {
      // The height follows the layout, as in the panel manager: once to bind, once at the measured height.
      const float width = panel.preferredWidth();
      panel.layout(renderer, width, panel.preferredHeight());
      const float height = panel.measureContentHeight(renderer, width);
      panel.layout(renderer, width, height);
      const auto w = static_cast<std::uint32_t>(width * kScale);
      const auto h = static_cast<std::uint32_t>(std::ceil(height) * kScale);
      target.setContentScale(kScale);
      target.setLogicalSize(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(std::ceil(height)));
      target.resize(w, h);
      TEST_CHECK(context.renderScene(target, panel.root()));
      if (shots != nullptr) {
        std::vector<std::uint8_t> pixels(std::size_t{w} * h * 4);
        TEST_CHECK(context.readPixels(target, pixels));
        std::ofstream(std::filesystem::path(shots) / std::format("{}-{}x{}.rgba", name, w, h), std::ios::binary)
            .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
      }
    };
    // One main loop turn: the deferred writes, then the level's commit when `wait` lets its timer run out.
    const auto turn = [](bool wait = false) {
      if (wait) {
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        TimerManager::instance().tick();
      }
      for (const auto& call : DeferredCall::takePending()) {
        call();
      }
    };
    const auto key = [&](std::uint32_t sym, std::uint32_t modifiers = 0) {
      const bool handled = panel.handleGlobalKey(sym, modifiers, true, false);
      (void)panel.handleGlobalKey(sym, modifiers, false, false);
      return handled;
    };
    const auto dock = [&config]() -> const DockSettings& { return dockSettings(config.config()); };
    const auto enter = [&] {
      if (!key(XKB_KEY_Return)) {
        Access::enter(panel);
      }
    };

    Access::type(panel, "dock");
    draw("20-settings");

    // A switch flips in its row; the search stays as it was.
    Access::select(panel, "entry:dock.magnification");
    const bool before = dock().magnification;
    const std::size_t rows = Access::results(panel);
    enter();
    TEST_CHECK(Access::control(panel).on == !before);
    turn();
    TEST_CHECK(dock().magnification == !before);
    TEST_CHECK(Access::control(panel).on == !before && Access::results(panel) == rows);
    draw("21-switch");
    enter(); // on again: the magnified size shows only then
    turn();
    TEST_CHECK(dock().magnification == before);

    // Enter starts a level, Left and Right move it, Escape puts it back.
    Access::select(panel, "entry:dock.magnification_scale");
    // In steps of 0.05, so the float compares exactly.
    const auto steps = [](double value) { return std::lround(value * 20.0); };
    const long size = steps(dock().magnificationScale);
    TEST_CHECK(!key(XKB_KEY_Right));
    enter();
    TEST_CHECK(Access::control(panel).adjusting);
    TEST_CHECK(key(XKB_KEY_Right));
    TEST_CHECK(key(XKB_KEY_Right));
    TEST_CHECK(steps(Access::control(panel).value) == size + 2);
    draw("22-level");
    turn(true);
    TEST_CHECK(steps(dock().magnificationScale) == size + 2);
    TEST_CHECK(Access::control(panel).adjusting);
    TEST_CHECK(key(XKB_KEY_Escape));
    turn();
    TEST_CHECK(steps(dock().magnificationScale) == size && !Access::control(panel).adjusting);
    TEST_CHECK(!config.hasOverride({"dock", "magnification_scale"}));

    // Enter keeps it, also before the commit timer ran.
    enter();
    TEST_CHECK(key(XKB_KEY_Right));
    TEST_CHECK(key(XKB_KEY_Return));
    turn();
    TEST_CHECK(steps(dock().magnificationScale) == size + 1 && !Access::control(panel).adjusting);
    // Put Back the Default, from the actions; only the pin and the nickname stand under it.
    TEST_CHECK(key(XKB_KEY_k, KeyMod::Ctrl));
    TEST_CHECK(key(XKB_KEY_Up));
    TEST_CHECK(key(XKB_KEY_Up));
    TEST_CHECK(key(XKB_KEY_Up));
    TEST_CHECK(Access::currentAction(panel) == "Put Back the Default");
    draw("23-setting-actions");
    TEST_CHECK(key(XKB_KEY_Return));
    turn();
    TEST_CHECK(steps(dock().magnificationScale) == size && !Access::actionsOpen(panel));
    TEST_CHECK(steps(Access::control(panel).value) == size);

    // The choices open where the actions do, on the one in use; Escape leaves them in one step.
    Access::select(panel, "entry:dock.position");
    enter();
    TEST_CHECK(Access::actionsOpen(panel) && Access::currentAction(panel) == "Bottom");
    draw("24-choices");
    TEST_CHECK(key(XKB_KEY_Escape) && !Access::actionsOpen(panel));
    enter();
    TEST_CHECK(key(XKB_KEY_Down));
    TEST_CHECK(key(XKB_KEY_Return));
    turn();
    TEST_CHECK(Access::control(panel).text != "Bottom" && !Access::actionsOpen(panel));
    TEST_CHECK(config.hasOverride({"dock", "position"}));

    // A refused change says so and the row shows what is true.
    refuse = true;
    Access::select(panel, "entry:dock.magnification");
    enter();
    turn();
    TEST_CHECK(failed == std::vector<std::string>{"Magnification"});
    TEST_CHECK(Access::control(panel).on == dock().magnification);

    refuse = false;

    // A nickname: the field asks for it, Enter keeps it, and typing it finds the setting first.
    const auto nicknames = [&config] { return launcherSettings(config.config()).nicknames; };
    const auto pick = [&](const std::string& action) {
      TEST_CHECK(key(XKB_KEY_k, KeyMod::Ctrl));
      Access::filter(panel, action);
      TEST_CHECK(key(XKB_KEY_Return));
    };
    Access::select(panel, "entry:dock.magnification");
    pick("set nick");
    TEST_CHECK(Access::actionsOpen(panel) && Access::shown(panel) == 0);
    draw("28-nickname-empty");
    TEST_CHECK(key(XKB_KEY_Return)); // nothing typed: nothing to keep
    Access::filter(panel, " Zoom");
    TEST_CHECK(Access::currentAction(panel) == "Use “zoom”");
    draw("29-nickname");
    TEST_CHECK(key(XKB_KEY_Return));
    turn();
    TEST_CHECK(!Access::actionsOpen(panel));
    TEST_CHECK(nicknames().size() == 1 && nicknames().at("zoom") == "Settings:entry:dock.magnification");
    Access::type(panel, "zoom");
    TEST_CHECK(Access::firstId(panel) == "entry:dock.magnification");
    // Another result takes the name over, and says whose it was; Escape goes back one step.
    Access::type(panel, "dock");
    Access::select(panel, "entry:dock.position");
    pick("set nick");
    Access::filter(panel, "zoom");
    TEST_CHECK(Access::currentAction(panel) == "Use “zoom” instead of “Magnification”");
    TEST_CHECK(key(XKB_KEY_Escape));
    TEST_CHECK(Access::actionsOpen(panel) && Access::shown(panel) > 1);
    TEST_CHECK(key(XKB_KEY_Escape));
    TEST_CHECK(!Access::actionsOpen(panel));
    pick("set nick");
    Access::filter(panel, "zoom");
    TEST_CHECK(key(XKB_KEY_Return));
    turn();
    TEST_CHECK(nicknames().size() == 1 && nicknames().at("zoom") == "Settings:entry:dock.position");
    pick("remove nick");
    turn();
    TEST_CHECK(nicknames().empty());
    // A key runs a result without the launcher: a switch flips.
    const bool magnified = dock().magnification;
    TEST_CHECK(panel.runResult("Settings", "entry:dock.magnification"));
    turn();
    TEST_CHECK(dock().magnification == !magnified);
    TEST_CHECK(panel.runResult("Settings", "entry:dock.magnification"));
    turn();
    TEST_CHECK(!panel.runResult("Settings", "entry:dock.gone") && !panel.runResult("Nobody", "x"));

    // A typed value is set by one Enter, and the next one after it.
    Access::type(panel, "volume 40");
    TEST_CHECK(Access::control(panel).typed && Access::control(panel).value == 40.0);
    draw("25-value");
    enter();
    TEST_CHECK(ran == std::vector<std::string>{"shell:volume-set 40%"} && !Access::control(panel).adjusting);
    Access::type(panel, "volume 60%");
    enter();
    TEST_CHECK(ran.back() == "shell:volume-set 60%");
    // Its name alone moves like a setting, from what was just set.
    Access::type(panel, "volume");
    Access::select(panel, "level:volume");
    enter();
    TEST_CHECK(key(XKB_KEY_Right) && ran.back() == "shell:volume-set 65%");
    draw("26-command-level");
    TEST_CHECK(key(XKB_KEY_Escape) && ran.back() == "shell:volume-set 60%");
    Access::type(panel, "screenshot");
    draw("27-commands");

    // Down on the empty field lists what was used last and the last search; Up goes back to the bare field.
    Access::type(panel, "");
    TEST_CHECK(Access::results(panel) == 0);
    TEST_CHECK(key(XKB_KEY_Down));
    TEST_CHECK(Access::results(panel) == 2 && Access::firstId(panel) == "level:volume");
    draw("30-suggestions");
    TEST_CHECK(key(XKB_KEY_Down) && Access::firstId(panel) == "volume 60%");
    enter();
    TEST_CHECK(Access::text(panel) == "volume 60%" && Access::control(panel).typed);
    Access::type(panel, "");
    TEST_CHECK(key(XKB_KEY_Down) && key(XKB_KEY_Up) && Access::results(panel) == 0);
    // Up brings the last search back, then the one before it.
    TEST_CHECK(key(XKB_KEY_Up) && Access::text(panel) == "volume 60%");
    TEST_CHECK(key(XKB_KEY_Up) && Access::text(panel) == "volume 40");
    // A pinned result leads, and a used one can be taken off.
    Access::type(panel, "dock");
    Access::select(panel, "entry:dock.position");
    TEST_CHECK(key(XKB_KEY_period, KeyMod::Ctrl));
    turn();
    TEST_CHECK(launcherSettings(config.config()).favorites == std::vector<std::string>{"Settings:entry:dock.position"});
    Access::type(panel, "");
    TEST_CHECK(key(XKB_KEY_Down) && Access::firstId(panel) == "entry:dock.position" && Access::results(panel) == 3);
    draw("31-pinned");
    Access::select(panel, "level:volume");
    pick("remove from");
    TEST_CHECK(Access::results(panel) == 2);
    // Without usage tracking only the pin is left, and nothing once it goes.
    TEST_CHECK(config.setOverride({"shell", "launcher", "track_usage"}, false));
    turn();
    TEST_CHECK(Access::results(panel) == 1 && Access::firstId(panel) == "entry:dock.position");
    TEST_CHECK(key(XKB_KEY_period, KeyMod::Ctrl));
    turn();
    Access::type(panel, "");
    (void)key(XKB_KEY_Down);
    (void)key(XKB_KEY_Up);
    TEST_CHECK(Access::results(panel) == 0 && Access::text(panel).empty());
    TEST_CHECK(config.clearOverride({"shell", "launcher", "track_usage"}));
    turn();

    // "gh " becomes a token and the rest its value; Backspace on the empty value gives the letters back.
    Access::type(panel, "gh");
    TEST_CHECK(Access::firstId(panel) == "ask:gh");
    enter();
    TEST_CHECK(Access::text(panel).empty() && Access::firstId(panel) == "link:gh:");
    Access::type(panel, "andromeda dock");
    TEST_CHECK(Access::firstId(panel) == "link:gh:andromeda dock" && Access::text(panel) == "andromeda dock");
    draw("32-quicklink");
    TEST_CHECK(key(XKB_KEY_Escape) && Access::text(panel).empty() && Access::results(panel) == 0);
    Access::type(panel, "gh ");
    TEST_CHECK(key(XKB_KEY_BackSpace) && Access::text(panel) == "gh" && Access::firstId(panel) == "ask:gh");
    // A typed address is saved under a short name from its actions.
    Access::type(panel, "https://example.com/find?q={query}");
    pick("save as");
    Access::filter(panel, "two words");
    TEST_CHECK(Access::shown(panel) == 0);
    Access::filter(panel, "Ex");
    TEST_CHECK(Access::currentAction(panel) == "Use “ex”");
    draw("33-quicklink-name");
    TEST_CHECK(key(XKB_KEY_Return));
    turn();
    Access::type(panel, "ex a&b");
    TEST_CHECK(Access::firstId(panel) == "link:ex:a&b" && Access::text(panel) == "a&b");
    TEST_CHECK(key(XKB_KEY_Escape));
    Access::type(panel, "dock");

    // Closing the sheet on a level that just moved keeps it.
    Access::select(panel, "entry:dock.magnification_scale");
    enter();
    TEST_CHECK(key(XKB_KEY_Right));
    panel.onClose();
    turn();
    TEST_CHECK(steps(dock().magnificationScale) == size + 1);
    target.destroy();
  }
  removeTree(dir);
  return 0;
}
