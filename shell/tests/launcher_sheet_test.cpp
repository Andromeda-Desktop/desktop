// Draws the real search sheet offscreen and drives it with keys: the list, a file's preview, the actions beside it.
// LAUNCHER_SHEET_SHOTS=dir also writes each step there as raw RGBA (name-WxH.rgba).
#include "core/input/key_modifiers.h"
#include "core/timer_manager.h"
#include "i18n/i18n_service.h"
#include "launcher/files_provider.h"
#include "launcher/store_provider.h"
#include "render/core/renderer.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/input_area.h"
#include "shell/launcher/launcher_panel.h"
#include "shell/panel/panel_manager.h"
#include "tests/launcher_panel_test_access.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "util/file_utils.h"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <thread>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  std::vector<std::string> g_ran;
  bool g_emojiLoading = false;

  // Canned rows under a real provider id; files list the real Files actions.
  class CannedProvider final : public LauncherProvider {
  public:
    CannedProvider(std::string id, std::vector<LauncherResult> results) : m_id(std::move(id)), m_results(std::move(results)) {
      m_files.setHooks({.trash = [](const std::filesystem::path&) {},
                        .phones = [] { return std::vector<std::pair<std::string, std::string>>{{"p", "Pixel 9"}}; },
                        .send = [](const std::string&, const std::filesystem::path&) {}});
    }
    [[nodiscard]] std::vector<LauncherCategory> categories() const override {
      return m_id == "Emoji" ? std::vector<LauncherCategory>{{"Smileys", "mood-smile"}} : std::vector<LauncherCategory>{};
    }
    [[nodiscard]] std::string_view defaultPrefix() const override {
      return m_id == "Clipboard" ? "clip" : m_id == "Emoji" ? "emo" : "";
    }
    [[nodiscard]] std::string_view id() const override { return m_id; }
    [[nodiscard]] std::string displayName() const override { return m_id; }
    [[nodiscard]] std::string_view defaultGlyphName() const override { return "file"; }
    [[nodiscard]] bool trackUsage() const override { return m_id == "Emoji"; }
    [[nodiscard]] bool isLoading() const override { return m_id == "Emoji" && g_emojiLoading; }
    [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override {
      if (isLoading()) {
        return {};
      }
      // A sum has its answer and the web row.
      if (text.contains('*') ? m_id != "Calculator" && m_id != "Web" : m_id == "Calculator") {
        return {};
      }
      if (text == "krita" || text == "photoshop") {
        auto web = m_id == "Web" ? m_results : std::vector<LauncherResult>{}; // the store has these to itself
        for (LauncherResult& row : web) {
          row.title = std::format("Search the web for “{}”", text);
        }
        return web;
      }
      if (m_id == "Applications") {
        return text.empty() ? m_results : std::vector<LauncherResult>{}; // the apps grid's list, for an empty field only
      }
      return text.empty() && m_id != "Clipboard" && m_id != "Emoji" ? std::vector<LauncherResult>{} : m_results;
    }
    bool activate(const LauncherResult& result) override {
      g_ran.push_back(result.id + " open");
      return false; // keeps the panel open under test
    }
    [[nodiscard]] std::vector<LauncherAction> actions(const LauncherResult& result) const override {
      return m_id == "Files" ? m_files.actions(result) : std::vector<LauncherAction>{};
    }
    LauncherActionOutcome runAction(const LauncherResult& result, std::string_view action) override {
      g_ran.push_back(std::filesystem::path(result.id).filename().string() + " " + std::string(action));
      return LauncherActionOutcome::Stay;
    }
    [[nodiscard]] std::string previewText(const LauncherResult& result) const override {
      return result.title.ends_with(".pdf") ? "…the river budget rose by 12 % after the spring report" : "";
    }
    [[nodiscard]] bool asksAgain(const LauncherResult&) const override { return m_id == "Session"; }

  private:
    std::string m_id;
    std::vector<LauncherResult> m_results;
    FilesProvider m_files{nullptr, nullptr, [](auto done) { done({}); }};
  };

  // A store with three apps that answers at once; LAUNCHER_SHEET_ICONS=dir holds their icons as <id>.png.
  struct TinyStore final : StoreService {
    std::vector<StoreJob> list;
    std::function<void()> onJobs;

    void search(const std::string& query, std::uint32_t, std::function<void(std::vector<StoreApp>)> done) override {
      const char* icons = std::getenv("LAUNCHER_SHEET_ICONS");
      const std::string program = query == "photoshop" ? "Photoshop" : "";
      const auto app = [&](const char* id, const char* name, const char* maker, bool verified) {
        return StoreApp{.id = id, .name = name, .developer = maker, .verified = verified,
                        .icon = icons == nullptr ? "" : std::format("{}/{}.png", icons, id), .insteadOf = program};
      };
      const StoreApp krita = app("org.kde.krita", "Krita", "Krita Foundation", true);
      done(query == "krita"          ? std::vector{krita}
               : query == "photoshop" ? std::vector{app("org.gimp.GIMP", "GIMP", "The GIMP team", true), krita,
                                                    app("org.darktable.Darktable", "darktable", "The darktable team", false)}
                                      : std::vector<StoreApp>{});
    }
    void offer(const std::string&, std::function<void(std::optional<StoreOffer>)> done) override {
      done(StoreOffer{.downloadBytes = 142'000'000, .permissions = {"files:home", "network", "sockets:pulseaudio"}});
    }
    void install(const std::string& id, Failed) override {
      list.push_back({.number = 1, .kind = "install", .app = id, .state = "running", .bytesDone = 62, .bytesTotal = 100});
      onJobs();
    }
    void cancel(std::uint32_t) override {
      list.front().state = "cancelled";
      onJobs();
    }
    const std::vector<StoreJob>& jobs() const override { return list; }
    void setJobsCallback(std::function<void()> callback) override { onJobs = std::move(callback); }
    void catalogue(std::function<void(std::optional<StoreCatalogue>)> done) override { done(StoreCatalogue{.state = "ready", .apps = 3}); }
    void setCatalogueCallback(std::function<void(const StoreCatalogue&)>) override {}
  };

} // namespace

class LauncherPanelTestAccess::Sheet {
public:
  static void type(LauncherPanel& panel, const std::string& text) {
    panel.m_ui.input->setValue(text);
    if (panel.m_actions.open) {
      panel.filterActions(text);
    } else {
      panel.onInputChanged(text);
    }
  }
  static void mode(LauncherPanel& panel, std::string_view id) { panel.setMode(id); }
  static bool actionsOpen(const LauncherPanel& panel) { return panel.m_actions.open; }
  static std::vector<std::string> shown(const LauncherPanel& panel) {
    std::vector<std::string> ids;
    for (const auto& action : panel.m_actions.shown) {
      ids.push_back(action.id);
    }
    return ids;
  }
  static bool picture(const LauncherPanel& panel) { return panel.m_ui.previewShotArea->visible(); }
  static bool clickPicture(LauncherPanel& panel) { return panel.m_ui.previewShotArea->activate(); }
  static bool openShown(const LauncherPanel& panel) { return panel.m_ui.previewOpen->visible(); }
  static bool clickOpen(LauncherPanel& panel) { return panel.m_ui.previewOpen->inputArea()->activate(); }
  static bool preview(const LauncherPanel& panel) { return panel.previewSplit(); }
  static const std::string& title(const LauncherPanel& panel, std::size_t i) { return panel.m_results[i].title; }
  static const LauncherResult& result(const LauncherPanel& panel) { return panel.m_results[panel.m_selectedIndex]; }
  static const std::string& field(const LauncherPanel& panel) { return panel.m_ui.input->value(); }
  static std::size_t selected(const LauncherPanel& panel) { return panel.m_selectedIndex; }
  static float listWidth(const LauncherPanel& panel) { return panel.m_ui.results->width(); }
  static float paneWidth(const LauncherPanel& panel) { return panel.m_ui.actionsPane->width(); }
};
using Access = LauncherPanelTestAccess::Sheet;

TEST_MAIN(launcher_sheet) {
  i18n::Service::instance().init("en");
  const auto dir = std::filesystem::temp_directory_path() / std::format("launcher-sheet-{}", getpid());
  std::filesystem::create_directories(dir);
  setenv("XDG_STATE_HOME", dir.c_str(), 1);
  std::filesystem::create_directories(FileUtils::stateDir());
  std::ofstream(FileUtils::stateDir() + "/recently_used.json") << R"({"Emoji": ["emoji-0"]})";
  const std::string report = (dir / "Quarterly report.pdf").string();
  std::ofstream(report) << std::string(1'258'291, 'x');

  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  context.setTextFontFamily("Inter");
  setPalette(tokenPalette(false));
  constexpr float kScale = 2.0F;
  ScaledRenderer renderer(context, kScale);

  PanelManager manager;
  // A page: white with grey lines, as tall as A4.
  ThumbnailService thumbnails(
      [](const std::string& path, int px) -> std::optional<thumbnail_pipeline::Pixels> {
        if (!path.ends_with(".pdf")) {
          return std::nullopt;
        }
        thumbnail_pipeline::Pixels page{.rgba = {}, .width = px * 7 / 10, .height = px};
        page.rgba.assign(static_cast<std::size_t>(page.width * page.height * 4), 255);
        for (int y = px / 10; y < px * 8 / 10; ++y) {
          const int line = y / (px / 40 + 1);
          for (int x = page.width / 10; line % 3 == 0 && x < page.width * (line % 4 == 0 ? 6 : 9) / 10; ++x) {
            std::fill_n(&page.rgba[static_cast<std::size_t>((y * page.width + x) * 4)], 3, std::uint8_t{205});
          }
        }
        return page;
      },
      1
  );
  LauncherPanel panel(nullptr, nullptr, nullptr);
  panel.setThumbnails(thumbnails);
  panel.addProvider(std::make_unique<CannedProvider>(
      "Files",
      std::vector<LauncherResult>{
          {.id = report, .title = "Quarterly report.pdf", .subtitle = "Documents", .glyphName = "file-type-pdf", .presentation = "file", .score = 9},
          {.id = "/w/Reports 2026", .title = "Reports 2026", .subtitle = "Work", .glyphName = "folder", .presentation = "folder", .score = 7},
          {.id = "/t/Report template.odt", .title = "Report template.odt", .subtitle = "Templates", .glyphName = "file-text", .presentation = "file", .score = 6},
      }
  ));
  panel.addProvider(std::make_unique<CannedProvider>(
      "Windows", std::vector<LauncherResult>{{.id = "w", .title = "Crash reports – Terminal", .subtitle = "Window", .glyphName = "terminal-2", .score = 8}}
  ));
  panel.addProvider(std::make_unique<CannedProvider>(
      "Session", std::vector<LauncherResult>{{.id = "session:0:reboot", .title = "Restart", .subtitle = "Command", .glyphName = "refresh", .score = 5}}
  ));
  panel.addProvider(std::make_unique<CannedProvider>(
      "Web", std::vector<LauncherResult>{{.id = "web", .title = "Search the web for “report”", .glyphName = "world-search", .score = 99}}
  ));

  panel.addProvider(std::make_unique<CannedProvider>(
      "Calculator",
      std::vector<LauncherResult>{{.id = "math", .title = "= 1,452", .subtitle = "12 * 121", .glyphName = "calculator", .presentation = "answer", .score = 10000}}
  ));
  panel.addProvider(std::make_unique<CannedProvider>(
      "Applications", std::vector<LauncherResult>{{.id = "app", .title = "Archive Manager", .glyphName = "app-window"}}
  ));

  std::optional<bool> storeAllowed = true;
  panel.addProvider(std::make_unique<StoreProvider>(
      std::make_unique<TinyStore>(),
      StoreProvider::Hooks{.allowed = [&storeAllowed] { return storeAllowed; },
                           .allow = [&storeAllowed](bool yes) { storeAllowed = yes; },
                           .starts = [](const std::string&) { return false; }, .installed = [](const std::string&) { return false; },
                           .named = [](const std::string&) { return false; }, .open = {},
                           .hasWindow = [] { return false; }, .show = {}, .ended = {}}
  ));

  // Two paste modes; neither joins the search above, their prefix keeps them out.
  panel.addProvider(std::make_unique<CannedProvider>(
      "Clipboard",
      std::vector<LauncherResult>{
          {.id = "1", .title = "just build shell && meson test", .subtitle = "Terminal, 09:12", .glyphName = "clipboard-text", .category = "Today", .presentation = "clipboard-text"},
          {.id = "2", .title = "Meet at the river at five", .subtitle = "Notes, 08:40", .glyphName = "clipboard-text", .category = "Today", .presentation = "clipboard-text"},
          {.id = "3", .title = "Image", .subtitle = "08:20", .glyphName = "photo", .category = "Today", .presentation = "clipboard-image"},
      }
  ));
  std::vector<LauncherResult> faces;
  for (int i = 0; i < 120; ++i) {
    faces.push_back({.id = std::format("emoji-{}", i), .title = "face", .badge = "☺", .category = "Smileys"});
  }
  panel.addProvider(std::make_unique<CannedProvider>("Emoji", std::move(faces)));
  RenderTarget target;
  target.createOffscreen(context);
  const char* shots = std::getenv("LAUNCHER_SHEET_SHOTS");
  panel.create();
  panel.onOpen("");
  const auto draw = [&](const char* name) {
    const float width = panel.preferredWidth();
    // The height follows the layout, as in the panel manager: once to bind, once at the measured height.
    panel.layout(renderer, width, panel.preferredHeight());
    const float height = panel.measureContentHeight(renderer, width);
    panel.layout(renderer, width, height);
    TEST_CHECK(height > 0.0F && height <= panel.preferredHeight());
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
    return height;
  };
  const auto key = [&](std::uint32_t sym, std::uint32_t modifiers = 0) {
    const bool handled = panel.handleGlobalKey(sym, modifiers, true, false);
    (void)panel.handleGlobalKey(sym, modifiers, false, false);
    return handled;
  };

  // Empty: the search line alone.
  TEST_CHECK(draw("1-empty") < 80.0F);
  // No app is in sight, so no key opens or changes one.
  (void)key(XKB_KEY_Return);
  (void)key(XKB_KEY_Return, KeyMod::Ctrl);
  (void)key(XKB_KEY_k, KeyMod::Ctrl);
  TEST_CHECK(g_ran.empty() && !Access::actionsOpen(panel));

  // A file on top: its preview stands beside the list. The web row scores highest and still closes the list.
  Access::type(panel, "report");
  // The icon stands in until the picture is ready.
  for (int i = 0; i < 200 && !Access::picture(panel); ++i) {
    panel.layout(renderer, panel.preferredWidth(), panel.preferredHeight());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  TEST_CHECK(Access::picture(panel));
  draw("2-results");
  TEST_CHECK(Access::preview(panel));
  // A click on the picture opens the file.
  TEST_CHECK(Access::clickPicture(panel));
  TEST_CHECK(g_ran.size() == 1 && g_ran.front().ends_with("Quarterly report.pdf open"));
  g_ran.clear();
  const float narrow = Access::listWidth(panel);
  TEST_CHECK(narrow < panel.preferredWidth() - 200.0F);
  TEST_CHECK(key(XKB_KEY_Down));
  draw("3-window");
  TEST_CHECK(!Access::picture(panel));
  TEST_CHECK(Access::listWidth(panel) == narrow); // the list keeps its width while the user moves
  TEST_CHECK(key(XKB_KEY_Up));

  // Ctrl+K: the actions take the preview's place; typing filters them; Escape goes back to the same search.
  TEST_CHECK(key(XKB_KEY_k, KeyMod::Ctrl));
  draw("4-actions");
  TEST_CHECK(Access::actionsOpen(panel) && Access::paneWidth(panel) > 300.0F);
  TEST_CHECK(Access::shown(panel).front() == "open" && Access::shown(panel).back() == "trash");
  Access::type(panel, "pix");
  draw("5-filter");
  TEST_CHECK(Access::shown(panel) == std::vector<std::string>{"send:p"});
  TEST_CHECK(key(XKB_KEY_Return));
  TEST_CHECK(g_ran == std::vector<std::string>{"Quarterly report.pdf send:p"});
  TEST_CHECK(!Access::actionsOpen(panel) && Access::field(panel) == "report");
  TEST_CHECK(key(XKB_KEY_k, KeyMod::Ctrl));
  TEST_CHECK(key(XKB_KEY_Escape));
  TEST_CHECK(!Access::actionsOpen(panel) && Access::field(panel) == "report");

  // Direct keys run without opening the actions; Ctrl+Enter is the second action.
  g_ran.clear();
  TEST_CHECK(key(XKB_KEY_Return, KeyMod::Ctrl));
  TEST_CHECK(key(XKB_KEY_c, KeyMod::Ctrl));
  TEST_CHECK(key(XKB_KEY_Delete, KeyMod::Ctrl));
  TEST_CHECK((g_ran == std::vector<std::string>{
      "Quarterly report.pdf reveal", "Quarterly report.pdf copy-path", "Quarterly report.pdf trash"
  }));
  // Left and Right stay with the text cursor in a list; Right after the text goes into a folder.
  TEST_CHECK(!key(XKB_KEY_Left));
  g_ran.clear();
  while (Access::title(panel, Access::selected(panel)) != "Reports 2026") {
    TEST_CHECK(key(XKB_KEY_Down));
  }
  TEST_CHECK(key(XKB_KEY_Right));
  TEST_CHECK(g_ran == std::vector<std::string>{"Reports 2026 look-inside"});

  // Restart asks in its row; a second press too soon does not count, and moving away takes the question back.
  g_ran.clear();
  while (Access::title(panel, Access::selected(panel)) != "Restart") {
    TEST_CHECK(key(XKB_KEY_Down));
  }
  const std::size_t restart = Access::selected(panel);
  TEST_CHECK(key(XKB_KEY_Return));
  draw("6-ask");
  TEST_CHECK(Access::title(panel, restart) != "Restart");
  TEST_CHECK(key(XKB_KEY_Return));
  TEST_CHECK(g_ran.empty());
  TEST_CHECK(key(XKB_KEY_Up));
  TEST_CHECK(Access::title(panel, restart) == "Restart");

  // An answer is a card: taller than a row, the answer without its "=".
  Access::type(panel, "12 * 121");
  TEST_CHECK(draw("11-answer") > 64.0F + 92.0F + 50.0F);
  TEST_CHECK(!Access::preview(panel));
  TEST_CHECK(Access::title(panel, Access::selected(panel)) == "= 1,452");
  TEST_CHECK(key(XKB_KEY_Down));
  draw("12-answer-behind");

  // An app to install leads its search, with its maker, size and reach in the preview. Enter installs it: the row fills
  // up, the launcher stays, and Enter again lists Cancel.
  Access::type(panel, "krita");
  draw("13-store");
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  TimerManager::instance().tick();
  draw("13-store");
  TEST_CHECK(Access::preview(panel) && Access::result(panel).title == "Krita" && !Access::result(panel).control.has_value());
  TEST_CHECK(key(XKB_KEY_Return));
  draw("14-store-installing");
  TEST_CHECK(Access::result(panel).control.has_value() && Access::result(panel).control->text == "62%");
  TEST_CHECK(key(XKB_KEY_Return));
  draw("15-store-cancel");
  TEST_CHECK(Access::actionsOpen(panel) && Access::shown(panel) == std::vector<std::string>{"cancel"});
  TEST_CHECK(key(XKB_KEY_Return));
  TEST_CHECK(!Access::actionsOpen(panel) && !Access::result(panel).control.has_value());
  Access::type(panel, "photoshop");
  draw("16-store-instead");
  TEST_CHECK(Access::result(panel).title == "GIMP" && Access::result(panel).subtitle == "Instead of Photoshop");
  // Before the user said yes, search only asks; Enter lists the answers, and after a yes the apps take
  // the question's place.
  storeAllowed.reset();
  Access::type(panel, "krit");
  Access::type(panel, "krita");
  draw("17-store-question");
  TEST_CHECK(Access::result(panel).title == "Look for new apps on Flathub?");
  TEST_CHECK(key(XKB_KEY_Return));
  draw("18-store-answers");
  const std::vector<std::string> answers{"yes", "never"};
  TEST_CHECK(Access::actionsOpen(panel) && Access::shown(panel) == answers);
  TEST_CHECK(!storeAllowed.has_value() && key(XKB_KEY_Return));
  draw("19-store-answered");
  TEST_CHECK(storeAllowed == true && Access::result(panel).title == "Krita");

  Access::mode(panel, "Clipboard");
  draw("7-clipboard");
  TEST_CHECK(Access::preview(panel));
  TEST_CHECK(key(XKB_KEY_k, KeyMod::Ctrl));
  draw("8-clipboard-actions");
  TEST_CHECK(key(XKB_KEY_Escape));
  // Open pastes a clipboard entry: a click on its picture shows the picture instead.
  TEST_CHECK(!Access::picture(panel) && !Access::openShown(panel));
  TEST_CHECK(key(XKB_KEY_Down) && key(XKB_KEY_Down));
  draw("8b-clipboard-image");
  g_ran.clear();
  TEST_CHECK(Access::picture(panel) && Access::clickPicture(panel));
  TEST_CHECK(Access::openShown(panel) && Access::clickOpen(panel));
  TEST_CHECK((g_ran == std::vector<std::string>{"3 open-image", "3 open-image"}));
  // The sheet has its size before the emoji are read, so it does not jump when they come.
  const auto measured = [&] {
    panel.layout(renderer, panel.preferredWidth(), panel.preferredHeight());
    return panel.measureContentHeight(renderer, panel.preferredWidth());
  };
  g_emojiLoading = true;
  Access::mode(panel, "Emoji");
  const float loading = measured();
  g_emojiLoading = false;
  Access::mode(panel, "Emoji");
  TEST_CHECK(loading == measured());
  draw("9-emoji");
  TEST_CHECK(!Access::preview(panel));

  panel.onClose();
  target.destroy();
  std::filesystem::remove_all(dir);
  return 0;
}
