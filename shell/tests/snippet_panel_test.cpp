// Snippets in the real search sheet: one from the text just copied, one from the clipboard history with its name asked
// in the field, the preview, and a key that pastes. LAUNCHER_SHEET_SHOTS=dir also writes each step there as raw RGBA
// (name-WxH.rgba), in light and dark.
#include "async_file_wait.h"
#include "clipboard/clipboard_service.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "i18n/i18n_service.h"
#include "launcher/clipboard_provider.h"
#include "launcher/snippet_provider.h"
#include "render/core/renderer.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "security/secret_store.h"
#include "security/storage_key_provider.h"
#include "shell/launcher/launcher_panel.h"
#include "shell/panel/panel_manager.h"
#include "tests/clipboard_fake_compositor.h"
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
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

class LauncherPanelTestAccess::Snippet {
public:
  static void type(LauncherPanel& panel, const std::string& text) {
    panel.m_ui.input->setValue(text);
    panel.onInputChanged(text);
    panel.refreshResults();
  }
  static const LauncherResult& current(const LauncherPanel& panel) { return panel.m_results.at(panel.m_selectedIndex); }
  static void enter(LauncherPanel& panel) { panel.activateSelected(); }
  static bool actionsOpen(const LauncherPanel& panel) { return panel.m_actions.open; }
  static std::string currentAction(const LauncherPanel& panel) {
    return panel.m_actions.shown.at(panel.m_actions.current).title;
  }
  static void filter(LauncherPanel& panel, const std::string& text) {
    panel.m_ui.input->setValue(text);
    panel.filterActions(text);
  }
};
using Access = LauncherPanelTestAccess::Snippet;

TEST_MAIN(snippet_panel) {
  i18n::Service::instance().init("en");
  const auto dir = std::filesystem::temp_directory_path() / std::format("snippet-panel-{}", getpid());
  std::filesystem::create_directories(dir / "config");
  setenv("XDG_CONFIG_HOME", (dir / "config").c_str(), 1);
  setenv("XDG_STATE_HOME", (dir / "state").c_str(), 1);
  setenv("XDG_CACHE_HOME", (dir / "cache").c_str(), 1);

  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  context.setTextFontFamily("Inter");
  constexpr float kScale = 2.0F;
  ScaledRenderer renderer(context, kScale);

  clipboard_test::FakeCompositor fake;
  clipboard_test::gFake = &fake;
  {
    security::SecretStore store{std::make_unique<clipboard_test::UnavailableSecretBackend>()};
    security::StorageKeyProvider keys{store};
    ClipboardService clipboard{keys};
    (void)clipboard.bind(&clipboard_test::gManager, &clipboard_test::fakeOps(), clipboard_test::gSeat);

    ConfigService config;
    PanelManager manager;
    LauncherPanel panel(&config, nullptr, nullptr);
    std::string copied;
    std::string told;
    int pasted = 0;
    panel.addProvider(std::make_unique<ClipboardProvider>(&clipboard, nullptr, [](auto done) { done({}); }));
    panel.addProvider(std::make_unique<SnippetProvider>(
        dir / "snippets",
        SnippetProvider::Hooks{
            .copy =
                [&copied](const std::string& text, bool) {
                  copied = text;
                  return true;
                },
            .clipboard = [&clipboard] { return clipboard.clipboardText(); },
            .clock =
                [] {
                  return launcher::SnippetValues{.date = "25/12/2026", .time = "09:30", .clipboard = std::nullopt};
                },
            .open = {},
            .trash = {},
            .saved = [&told](const std::string& name, bool ok) { told = ok ? name : "not " + name; },
        }
    ));
    panel.setCopiedActivationCallback([&pasted](bool) { ++pasted; });

    RenderTarget target;
    target.createOffscreen(context);
    const char* shots = std::getenv("LAUNCHER_SHEET_SHOTS");
    setPalette(tokenPalette(true));
    panel.create();
    panel.onOpen("");
    const auto draw = [&](const char* name) {
      for (const bool dark : {false, true}) {
        setPalette(tokenPalette(!dark));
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
          const std::string file = std::format("{}-{}-{}x{}.rgba", name, dark ? "dark" : "light", w, h);
          std::ofstream(std::filesystem::path(shots) / file, std::ios::binary)
              .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
        }
      }
      setPalette(tokenPalette(true));
    };
    const auto turn = [] {
      TEST_CHECK(waitWritesLanded());
      for (const auto& call : DeferredCall::takePending()) {
        call();
      }
    };
    const auto key = [&](std::uint32_t sym, std::uint32_t modifiers = 0) {
      const bool handled = panel.handleGlobalKey(sym, modifiers, true, false);
      (void)panel.handleGlobalKey(sym, modifiers, false, false);
      return handled;
    };
    const auto enter = [&] {
      if (!key(XKB_KEY_Return)) {
        Access::enter(panel);
      }
    };

    int offers[3] = {};
    auto copy = [&, offer = std::size_t{0}](std::string_view text) mutable {
      clipboard_test::simulateCopy(
          clipboard, &offers[offer++], "text/plain;charset=utf-8", std::vector<std::uint8_t>(text.begin(), text.end())
      );
    };

    // The text just copied, under a new name: nothing is pasted.
    const std::string prefix = "/snip ";
    copy("Lakeside 6, Pokhara 33700\nNepal");
    Access::type(panel, prefix + "office");
    TEST_CHECK(Access::current(panel).title == "Save Copied Text as “office”");
    draw("1-new");
    TEST_CHECK(key(XKB_KEY_Down) && Access::current(panel).title == "New Snippet “office”");
    draw("1-write");
    TEST_CHECK(key(XKB_KEY_Up));
    enter();
    turn();
    TEST_CHECK(told == "office" && pasted == 0);

    // An older one, from the clipboard history: the field asks for the name.
    copy("Hi {clipboard},\n\nThank you for writing. I will come back to you by {date}.\n\nAlex");
    copy("Priya");
    panel.onOpen("");
    Access::type(panel, "/clip Thank");
    TEST_CHECK(Access::current(panel).presentation == "clipboard-text");
    TEST_CHECK(key(XKB_KEY_k, KeyMod::Ctrl));
    draw("2-clipboard-actions");
    Access::filter(panel, "save as sn");
    TEST_CHECK(Access::currentAction(panel) == "Save as Snippet…");
    TEST_CHECK(key(XKB_KEY_Return));
    TEST_CHECK(Access::actionsOpen(panel));
    Access::filter(panel, "Office");
    TEST_CHECK(Access::currentAction(panel) == "Replace Snippet “office”");
    Access::filter(panel, "thanks reply");
    TEST_CHECK(Access::currentAction(panel) == "Use “thanks reply”");
    draw("3-name");
    TEST_CHECK(key(XKB_KEY_Return));
    turn();
    TEST_CHECK(!Access::actionsOpen(panel) && told == "thanks reply" && pasted == 0);

    // Its name finds it from the main search, and Enter pastes it with the placeholders filled in.
    panel.onOpen("");
    Access::type(panel, "thanks");
    TEST_CHECK(Access::current(panel).id == "thanks reply");
    draw("4-search");
    enter();
    TEST_CHECK(pasted == 1);
    TEST_CHECK(copied == "Hi Priya,\n\nThank you for writing. I will come back to you by 25/12/2026.\n\nAlex");
    // A key does the same without the sheet.
    TEST_CHECK(panel.runResult("Snippets", "office") && pasted == 2 && copied == "Lakeside 6, Pokhara 33700\nNepal");
    TEST_CHECK(!panel.runResult("Snippets", "gone") && pasted == 2);

    panel.onOpen("");
    Access::type(panel, prefix);
    draw("5-all");
    TEST_CHECK(key(XKB_KEY_k, KeyMod::Ctrl));
    draw("6-actions");
    panel.onClose();
    target.destroy();
  }
  clipboard_test::gFake = nullptr;
  removeTree(dir);
  return 0;
}
