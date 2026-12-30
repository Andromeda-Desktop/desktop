// The Windows page: every look is a picture, at most four side by side, and a press writes it. Desktop layout only
// leads there. SETTINGS_PAGE_SHOTS=dir also writes the pages there as raw RGBA (name-WxH.rgba), in light and dark, over the
// picture SETTINGS_PAGE_WALL=file.
#include "async_file_wait.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "i18n/i18n_service.h"
#include "render/core/renderer.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "shell/settings/settings_content_desktop_layout.h"
#include "shell/settings/settings_content_windows.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_selection_style.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/label.h"
#include "ui/palette.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <set>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

  using settings::SettingEntry;
  using settings::SettingsSection;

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

  // The picture that is `name` to a screen reader, or null.
  Node* pictureOf(Node& root, std::string_view name) {
    return find(root, [name](Node& node) {
      return dynamic_cast<Button*>(&node) != nullptr
          && node.accessible() != nullptr
          && node.accessible()->role == AccessibleRole::RadioButton
          && node.accessible()->name == name
          && node.height() > 40.0F;
    });
  }

  bool says(Node& root, std::string_view text) {
    return find(root, [text](Node& node) {
      const auto* label = dynamic_cast<Label*>(&node);
      return label != nullptr && label->text() == text;
    }) != nullptr;
  }

  void press(Node* node) {
    TEST_CHECK(node != nullptr);
    Node* area = find(*node, [](Node& each) { return dynamic_cast<InputArea*>(&each) != nullptr; });
    TEST_CHECK(area != nullptr && static_cast<InputArea*>(area)->activate());
  }

  std::pair<float, float> place(Node& node) {
    std::pair<float, float> at{0.0F, 0.0F};
    Node::absolutePosition(&node, at.first, at.second);
    return at;
  }

  SettingEntry row(SettingsSection section, std::vector<std::string> path, settings::SettingControl control) {
    SettingEntry entry;
    entry.section = section;
    entry.path = std::move(path);
    entry.control = std::move(control);
    return entry;
  }

  // A choice of the compositor's, its options named as the registry names them.
  SettingEntry choice(
      SettingsSection section, std::vector<std::string> path, std::string_view words, std::string selected,
      std::initializer_list<std::string_view> values
  ) {
    settings::SelectSetting select;
    for (const std::string_view value : values) {
      select.options.push_back({
          .value = std::string(value),
          .label = i18n::tr(std::format("settings.{}.{}", words, value)),
          .description = {},
          .tooltip = {},
      });
    }
    select.selectedValue = std::move(selected);
    return row(section, std::move(path), std::move(select));
  }

  // The page's rows as a running desktop gives them.
  std::vector<SettingEntry> windowsRows() {
    using S = SettingsSection;
    std::vector<SettingEntry> rows;
    rows.push_back(choice(
        S::Layout, {"andromeda", "layout", "mode"}, "schema.andromeda.layout-mode.options", "scrolling",
        {"floating", "scrolling", "dwindle", "master"}
    ));
    rows.push_back(
        row(S::Layout, {"andromeda", "layout", "gap"}, settings::StepperSetting{.value = 10, .maxValue = 500})
    );
    rows.push_back(choice(
        S::Overview, {"andromeda", "overview", "style"}, "schema.andromeda.overview-style.options", "deck",
        {"spaces", "taskview", "strip", "deck", "grid"}
    ));
    rows.push_back(
        row(S::Overview, {"shell", "andromeda_overview_close_on_launch_enabled"}, settings::ToggleSetting{})
    );
    SettingEntry each = row(S::Layout, {"andromeda", "workspaces", "per-workspace"}, settings::ButtonSetting{});
    each.subtitle = "All the same";
    rows.push_back(std::move(each));
    rows.push_back(choice(
        S::Layout, {"andromeda", "appearance", "title_bar", "mode"},
        "schema.andromeda.appearance-title-bar-mode.options", "auto", {"auto", "on", "off"}
    ));
    rows.push_back(choice(
        S::Layout, {"andromeda", "appearance", "title_bar", "style"},
        "schema.andromeda.appearance-title-bar-style.options", "andromeda", {"andromeda", "macos", "windows"}
    ));
    rows.push_back(choice(
        S::Layout, {"andromeda", "appearance", "title_bar", "button_position"},
        "schema.andromeda.appearance-title-bar-button-position.options", "right", {"left", "right"}
    ));
    rows.push_back(row(S::Windows, {"andromeda", "input", "focus", "follows_mouse"}, settings::ToggleSetting{}));
    rows.push_back(choice(
        S::Windows, {"shell", "window_switcher", "style"}, "options.shell.window-switcher-style", "carousel",
        {"carousel", "compact"}
    ));
    rows.push_back(row(S::Windows, {"shell", "window_switcher", "mru"}, settings::ToggleSetting{.checked = true}));
    return rows;
  }

} // namespace

TEST_MAIN(settings_windows_page) {
  i18n::Service::instance().init("en");
  const fs::path dir = fs::temp_directory_path() / std::format("windows-page-{}", getpid());
  const char* shots = std::getenv("SETTINGS_PAGE_SHOTS");
  const char* wall = std::getenv("SETTINGS_PAGE_WALL");
  fs::create_directories(dir);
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
  {
    ConfigService config;
    std::vector<SettingEntry> rows = windowsRows();
    std::string openPart;
    std::string openedPage;
    std::pair<std::string, std::string> written; // the last path and value a press wrote
    std::string unused[7];
    std::unordered_map<std::string, std::unordered_set<std::string>> groups;
    std::unique_ptr<Flex> page;
    RenderTarget target;
    target.createOffscreen(context);

    // The page `part` in a column of `width`.
    const auto build = [&](std::string_view part, float width) {
      settings::metrics::livePageColumn() = width;
      settings::SettingsControlFactory factory(settings::SettingsContentContext{
          .config = config.config(),
          .configService = &config,
          .part = std::string(part),
          .editingWidgetName = unused[0],
          .editingCapsuleGroupId = unused[1],
          .pendingDeleteWidgetSettingPath = unused[2],
          .renamingWidgetName = unused[3],
          .pendingGestureKey = unused[4],
          .pendingGestureVerb = unused[5],
          .actionsExpandedFor = unused[6],
          .expandedGroupsByPage = groups,
          .requestRebuild = [] {},
          .requestContentRebuild = [] {},
          .setOverride =
              [&](std::vector<std::string> path, ConfigOverrideValue value) {
                const auto* text = std::get_if<std::string>(&value);
                written = {path.back(), text != nullptr ? *text : std::string{}};
              },
      });
      std::vector<const SettingEntry*> shown;
      for (const SettingEntry& entry : rows) {
        shown.push_back(&entry);
      }
      page = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16, .fillWidth = true});
      const std::string file = wall != nullptr ? wall : "";
      if (part == "windows") {
        settings::addSettingsWindows(
            *page,
            {.rows = shown, .factory = &factory, .renderer = &renderer, .wallpaper = file,
             .parts = {.open = &openPart, .highlight = {}, .rebuild = [] {}}}
        );
      } else {
        settings::addSettingsDesktopLayout(
            *page,
            {.rows = shown, .factory = &factory, .renderer = &renderer, .wallpaper = file,
             .open = [&](std::string target, const std::string&) { openedPage = std::move(target); }}
        );
      }
      float height = 0.0F;
      for (int turn = 0; turn < 2; ++turn) {
        height = page->measure(renderer, LayoutConstraints{.maxWidth = width, .hasMaxWidth = true}).height;
        page->setSize(width, height);
        page->layout(renderer);
      }
      return height;
    };
    const auto draw = [&](std::string_view name, std::string_view part, float width) {
      if (shots == nullptr) {
        return;
      }
      for (const bool light : {true, false}) {
        setResolvedThemeLight(light);
        setPalette(tokenPalette(light));
        const float height = std::ceil(build(part, width));
        page->setFill(colorSpecFromRole(ColorRole::SolidRegular));
        const auto w = static_cast<std::uint32_t>(width * kScale);
        const auto h = static_cast<std::uint32_t>(height * kScale);
        target.setContentScale(kScale);
        target.setLogicalSize(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
        target.resize(w, h);
        TEST_CHECK(context.renderScene(target, page.get()));
        std::vector<std::uint8_t> pixels(std::size_t{w} * h * 4);
        TEST_CHECK(context.readPixels(target, pixels));
        const std::string file = std::format("{}-{}-{}x{}.rgba", name, light ? "light" : "dark", w, h);
        std::ofstream(fs::path(shots) / file, std::ios::binary)
            .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
      }
    };
    for (const auto& [name, width] : {std::pair{"normal", 792.0F}, {"narrow", 540.0F}, {"narrowest", 312.0F}}) {
      openPart = "switcher";
      draw(std::format("windows-{}", name), "windows", width);
      draw(std::format("desktop-layout-{}", name), "desktop-layout", width);
      openPart.clear();
    }

    for (const float width : {792.0F, 540.0F, 312.0F}) {
      (void)build("windows", width);
      // Every overview, in the columns of "How windows stand", a fifth under the first.
      const std::vector<std::string_view> stand{"Free", "In a row", "Tiled", "One big"};
      const std::vector<std::string_view> overview{"Spaces", "Task view", "Strip", "Deck", "Grid"};
      std::set<float> lines;
      for (std::size_t i = 0; i < overview.size(); ++i) {
        Node* over = pictureOf(*page, overview[i]);
        Node* column = pictureOf(*page, stand[i % stand.size()]);
        TEST_CHECK(over != nullptr && column != nullptr);
        TEST_CHECK(over->accessible()->checked == (overview[i] == "Deck"));
        TEST_CHECK(std::abs(place(*over).first - place(*column).first) < 1.0F);
        TEST_CHECK(std::abs(over->width() - column->width()) < 1.0F);
        TEST_CHECK(place(*over).first >= -0.5F && place(*over).first + over->width() <= width + 0.5F);
        lines.insert(place(*over).second);
      }
      TEST_CHECK(lines.size() == 2);
      for (const std::string_view buttons : {"Andromeda", "macOS", "Windows"}) {
        TEST_CHECK(pictureOf(*page, buttons) != nullptr);
      }
      TEST_CHECK(pictureOf(*page, "Carousel") == nullptr);
    }
    press(pictureOf(*page, "Grid"));
    TEST_CHECK(written == std::pair(std::string("style"), std::string("grid")));
    press(pictureOf(*page, "macOS"));
    TEST_CHECK(written == std::pair(std::string("style"), std::string("macos")));

    // The window switcher's part has its looks as pictures too.
    openPart = "switcher";
    (void)build("windows", 792.0F);
    TEST_CHECK(pictureOf(*page, "Carousel") != nullptr);
    press(pictureOf(*page, "Compact"));
    TEST_CHECK(written.second == "compact");

    // Desktop layout says how windows stand and opens their page; it does not set the same things again.
    (void)build("desktop-layout", 792.0F);
    TEST_CHECK(says(*page, "Windows") && says(*page, "In a row"));
    TEST_CHECK(!says(*page, "Room between windows") && !says(*page, "Follows the pointer") && !says(*page, "Tiled"));
    Node* open = find(*page, [](Node& node) {
      return dynamic_cast<Button*>(&node) != nullptr
          && node.accessible() != nullptr
          && node.accessible()->name == "Windows";
    });
    press(open);
    TEST_CHECK(openedPage == "windows");
    page.reset();
    target.destroy();
  }
  removeTree(dir);
  return 0;
}
