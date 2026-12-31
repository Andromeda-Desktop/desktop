// The Wallpaper page while the wallpaper follows the time of day: four small pictures, and a grid that sets the picture
// of the chosen one. SETTINGS_PAGE_SHOTS=dir also writes the page there as raw RGBA (name-WxH.rgba), in light and dark,
// with the pictures of SETTINGS_PAGE_WALLS=dir.
#include "async_file_wait.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n_service.h"
#include "render/core/renderer.h"
#include "render/core/thumbnail_service.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "shell/settings/settings_content_wallpaper.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_registry.h"
#include "core/files/wallpaper_scanner.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/builders.h"
#include "ui/files/wallpaper_tile.h"
#include "ui/controls/button.h"
#include "ui/palette.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_settings.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

  Node* find(Node& root, const std::function<bool(Node&)>& wanted) {
    if (root.visible() && wanted(root)) {
      return &root;
    }
    for (const auto& child : root.children()) {
      if (Node* found = find(*child, wanted); found != nullptr) {
        return found;
      }
    }
    return nullptr;
  }

  // A control that is `name` to a screen reader, or null.
  Node* named(Node& root, std::string_view name) {
    return find(root, [name](Node& node) { return node.accessible() != nullptr && node.accessible()->name == name; });
  }

  void press(Node* node) {
    TEST_CHECK(node != nullptr);
    Node* area = find(*node, [](Node& each) { return dynamic_cast<InputArea*>(&each) != nullptr; });
    TEST_CHECK(area != nullptr && static_cast<InputArea*>(area)->activate());
  }

} // namespace

TEST_MAIN(settings_day_pictures) {
  i18n::Service::instance().init("en");
  const fs::path dir = fs::temp_directory_path() / std::format("day-pictures-{}", getpid());
  const char* shots = std::getenv("SETTINGS_PAGE_SHOTS");
  const char* given = std::getenv("SETTINGS_PAGE_WALLS");
  const fs::path walls = given != nullptr ? fs::path(given) : dir / "walls";
  fs::create_directories(dir / "config/andromeda/shell");
  if (given == nullptr) {
    fs::create_directories(walls);
    for (const char* name : {"1 Morning.jpg", "2 Day.jpg", "3 Evening.jpg", "4 Night.jpg"}) {
      std::ofstream(walls / name) << "x";
    }
  }
  setenv("XDG_CONFIG_HOME", (dir / "config").c_str(), 1);
  setenv("XDG_STATE_HOME", (dir / "state").c_str(), 1);
  setenv("XDG_CACHE_HOME", (dir / "cache").c_str(), 1);
  // The page shows ten pictures: none of this computer's own may push the test's out.
  setenv("ANDROMEDA_DATA_HOME", (dir / "data").c_str(), 1);
  setenv("ANDROMEDA_PACKAGED_WALLPAPERS_DIR", (dir / "packaged").c_str(), 1);
  std::ofstream(dir / "config/andromeda/shell/config.toml")
      << "[wallpaper]\ndirectory = \"" << walls.string() << "\"\n[wallpaper.default]\npath = \""
      << (walls / "2 Day.jpg").string() << "\"\n";

  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  context.setTextFontFamily("Inter");
  constexpr float kScale = 2.0F;
  ScaledRenderer renderer(context, kScale);
  {
    ConfigService config;
    WallpaperScanner scanner;
    ThumbnailService thumbnails;
    std::string display;
    std::string dayPart = "morning";
    settings::DayPictureFiles dayFiles;
    std::string openPart;
    std::vector<wallpaper::ReplacedSelection> replaced;
    std::string unused[7];
    std::unordered_map<std::string, std::unordered_set<std::string>> groups;
    std::unique_ptr<Flex> page;
    std::vector<settings::SettingEntry> registry;
    bool stale = true;

    const auto build = [&] {
      registry = settings::buildSettingsRegistry(config.config(), nullptr);
      std::vector<const settings::SettingEntry*> rows;
      for (const auto& entry : registry) {
        if (settings::settingEntryOnPart(entry, "wallpaper", {}, {})
            && (!entry.visibleWhen || entry.visibleWhen(config.config()))) {
          rows.push_back(&entry);
        }
      }
      settings::SettingsControlFactory factory(settings::SettingsContentContext{
          .config = config.config(),
          .configService = &config,
          .part = "wallpaper",
          .editingWidgetName = unused[0],
          .editingCapsuleGroupId = unused[1],
          .pendingDeleteWidgetSettingPath = unused[2],
          .renamingWidgetName = unused[3],
          .pendingGestureKey = unused[4],
          .pendingGestureVerb = unused[5],
          .actionsExpandedFor = unused[6],
          .expandedGroupsByPage = groups,
          .requestRebuild = [&stale] { stale = true; },
          .requestContentRebuild = [&stale] { stale = true; },
          .setOverride =
              [&](std::vector<std::string> path, ConfigOverrideValue value) {
                TEST_CHECK(config.setOverride(path, value));
                stale = true;
              },
      });
      page = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16, .fillWidth = true});
      page->setPadding(Tokens::spaceP24);
      settings::addSettingsWallpaper(
          *page, factory.context(),
          settings::WallpaperPickerContext{
              .thumbnails = &thumbnails,
              .scanner = scanner,
              .display = display,
              .dayPart = dayPart,
              .dayFiles = dayFiles,
              .replaced = replaced,
              .openPanel = [] {},
              .rows = rows,
              .factory = &factory,
              .renderer = &renderer,
              .wallpaper = wallpaperChoices(config).getWallpaperPath({}),
              .parts = {.open = &openPart, .rebuild = [&stale] { stale = true; }},
          }
      );
      stale = false;
    };
    // The page as the window has it once the scan, the thumbnails and the deferred calls have landed.
    constexpr float kWidth = 904.0F;
    float height = 0.0F;
    const auto settle = [&](int turns) {
      for (int turn = 0; turn < turns; ++turn) {
        for (const auto& call : DeferredCall::takePending()) {
          call();
        }
        if (stale) {
          build();
        }
        (void)thumbnails.uploadPending(renderer.textureManager());
        height = page->measure(renderer, LayoutConstraints{.maxWidth = kWidth, .hasMaxWidth = true}).height;
        page->setSize(kWidth, height);
        page->layout(renderer);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
    };
    scanner.setOnComplete([&stale] { stale = true; });
    RenderTarget target;
    target.createOffscreen(context);
    const auto draw = [&](const char* name) {
      for (const bool light : {true, false}) {
        setResolvedThemeLight(light);
        setPalette(tokenPalette(light));
        stale = true;
        settle(shots != nullptr ? 60 : 2);
        const auto w = static_cast<std::uint32_t>(kWidth * kScale);
        const auto h = static_cast<std::uint32_t>(std::ceil(height) * kScale);
        target.setContentScale(kScale);
        target.setLogicalSize(static_cast<std::uint32_t>(kWidth), static_cast<std::uint32_t>(std::ceil(height)));
        target.resize(w, h);
        TEST_CHECK(context.renderScene(target, page.get()));
        if (shots != nullptr) {
          std::vector<std::uint8_t> pixels(std::size_t{w} * h * 4);
          TEST_CHECK(context.readPixels(target, pixels));
          const std::string file = std::format("{}-{}-{}x{}.rgba", name, light ? "light" : "dark", w, h);
          std::ofstream(fs::path(shots) / file, std::ios::binary)
              .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
        }
      }
    };
    const auto tile = [&page](std::string_view file) {
      return find(*page, [file](Node& node) {
        const auto* each = dynamic_cast<WallpaperTile*>(&node);
        return each != nullptr && each->entry() != nullptr && each->entry()->absPath.filename() == file;
      });
    };
    const auto automation = [&config]() -> const WallpaperAutomationConfig& {
      return wallpaperSettings(config.config()).automation;
    };

    // A single picture, and a slideshow, as before.
    settle(20);
    TEST_CHECK(named(*page, "Night") == nullptr && tile("3 Evening.jpg") != nullptr);
    draw("1-picture");
    TEST_CHECK(config.setOverride({"wallpaper", "automation", "enabled"}, true));
    stale = true;
    settle(2);
    TEST_CHECK(named(*page, "Night") == nullptr);

    // By the time of day: the grid sets the morning first, then the part that is pressed; the wallpaper stays.
    TEST_CHECK(config.setOverride({"wallpaper", "automation", "order"}, std::string("time-of-day")));
    stale = true;
    settle(2);
    const std::string before = wallpaperChoices(config).getWallpaperPath({});
    press(tile("1 Morning.jpg"));
    settle(2);
    TEST_CHECK(automation().morning == (walls / "1 Morning.jpg").string() && automation().night.empty());
    for (const auto& [part, file] :
         {std::pair{"Day", "2 Day.jpg"}, {"Night", "4 Night.jpg"}, {"Evening", "3 Evening.jpg"}}) {
      press(named(*page, part));
      settle(2);
      TEST_CHECK(named(*page, part)->accessible()->checked == true);
      press(tile(file));
      settle(2);
    }
    TEST_CHECK(automation().day == (walls / "2 Day.jpg").string());
    TEST_CHECK(automation().evening == (walls / "3 Evening.jpg").string());
    TEST_CHECK(automation().night == (walls / "4 Night.jpg").string());
    TEST_CHECK(wallpaperChoices(config).getWallpaperPath({}) == before);
    draw("2-day");
    page.reset();
    target.destroy();
  }
  removeTree(dir);
  return 0;
}
