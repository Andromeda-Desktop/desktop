#include "i18n/i18n.h"
#include "shell/desktop/desktop_widget_settings_registry.h"
#include "shell/settings/setup_words.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "widgets/placed_widgets.h"

#include <algorithm>
#include <cstdlib>
#include <string>

namespace {

  using Json = nlohmann::json;

  settings::SettingEntry entry(std::string title, std::vector<std::string> path, settings::SettingControl control) {
    settings::SettingEntry out;
    out.title = std::move(title);
    out.path = std::move(path);
    out.control = std::move(control);
    return out;
  }

  void hiddenCharactersShow() {
    TEST_CHECK(setup::printable("a\nb\tc") == "a\\nb\\tc");
    TEST_CHECK(setup::commandText("a\n\n\tb") == "a↵\n↵\n\\tb");
    TEST_CHECK(setup::commandText("rm \xE2\x80\xAE/\r\n") == "rm \\u{202E}/\\r↵\n");
    TEST_CHECK(setup::printable("rm \xE2\x80\xAE/ \x1b[2J") == "rm \\u{202E}/ \\u{001B}[2J");
    TEST_CHECK(setup::printable("Zürich 東京") == "Zürich 東京");
    std::string name;
    for (int i = 0; i < 300; ++i) {
      name += "é";
    }
    TEST_CHECK(setup::shownName(name).size() == 400 + std::string("…").size());
    TEST_CHECK(setup::shownName("Studio desk") == "Studio desk");
    TEST_CHECK(setup::versionText("andromeda v2026.12.26") == "v2026.12.26");
    TEST_CHECK(setup::versionText("2026.12") == "2026.12");
  }

  void valuesReadAsSettingsShowsThem() {
    const auto mode = entry(
        "Mode", {"theme", "mode"}, settings::SelectSetting{.options = {{"dark", "Dark", {}}}, .selectedValue = "dark"}
    );
    TEST_CHECK(setup::valueText(&mode, "dark").text == "Dark");
    TEST_CHECK(setup::valueText(&mode, "sepia").text == "sepia");
    TEST_CHECK(setup::valueText(&mode, nullptr).text == i18n::tr("settings.setup.values.default"));

    const auto size = entry("Text size", {"a"}, settings::SliderSetting(1.0, 0.0, 2.0, 0.05, false));
    TEST_CHECK(setup::valueText(&size, 1.1).text == "110 %");
    const auto gap = entry("Gap", {"b"}, settings::StepperSetting{.value = 8, .valueSuffix = "px"});
    TEST_CHECK(setup::valueText(&gap, 12).text == "12 px");

    const auto sounds = entry("Sounds", {"c"}, settings::ToggleSetting{.checked = true});
    TEST_CHECK(setup::valueText(&sounds, false).text == i18n::tr("common.states.off"));

    TEST_CHECK(setup::valueText(nullptr, "/home/a/Pictures/coral bay.jpg").text == "coral bay.jpg");
    TEST_CHECK(setup::valueText(nullptr, "#0b8a7a").dot.has_value());
    TEST_CHECK(setup::valueText(nullptr, Json::array({"a", "b"})).text == "a, b");
    TEST_CHECK(setup::valueText(nullptr, "").text == i18n::tr("settings.setup.values.none"));
  }

  void settingsAreNamedNotPathed() {
    const std::vector<settings::SettingEntry> registry{
        entry("Folder", {"andromeda", "screenshot", "folder"}, settings::ToggleSetting{}),
    };
    const auto name = [&registry](std::string_view owner, std::string_view path) {
      return setup::settingName(registry, owner, path);
    };
    TEST_CHECK(name("compositor", "screenshot.folder").text == "Folder");
    TEST_CHECK(setup::listedName(registry, "compositor", "screenshot.folder").ends_with(": Folder"));
    TEST_CHECK(name("shell", "wallpaper.default").text == "Wallpaper");
    TEST_CHECK(name("shell", "wallpaper.default").known);
    TEST_CHECK(name("shell", "theme-overrides.font.ui").text == "Font");
    TEST_CHECK(name("compositor", "keybinds.Mod+Shift+t").text == "Shortcut Super+Shift+t");
    TEST_CHECK(name("shell", "theme-overrides.dock.icon").text == "Dock icon");
    TEST_CHECK(!name("shell", "theme-overrides.dock.icon").known);
    TEST_CHECK(name("app.terminal", "font.size").text == "Terminal font size");
    TEST_CHECK(name("files", "files/config/some-app/key_map.toml").text == "Some app key map");
    TEST_CHECK(setup::listedName(registry, "shell", "idle.lock_after") == "Idle lock after");
    TEST_CHECK(setup::commandTitle({.owner = "shell", .path = "hooks.started"}, registry) == "When the session starts");
  }

  void picturesAndWholeFilesReadAsWords() {
    setup::Plan plan;
    plan.changes = {
        {.part = setup::Part::Look, .owner = "shell", .path = "wallpaper.default",
         .old = {{"path", "/home/a/Pictures/coral-bay.png"}},
         .now = {{"path", "/home/a/.local/state/andromeda/setups/images/4b7c643d0aac9a36.png"}}},
        {.part = setup::Part::Look, .owner = "files", .path = "files/config/theme-overrides.toml", .old = nullptr,
         .now = std::string(64, 'a')},
    };
    const auto rows = setup::changeRows(setup::Part::Look, plan, {});
    TEST_CHECK(rows.size() == 2);
    TEST_CHECK(rows[0].old.text == "coral-bay.png");
    TEST_CHECK(rows[0].now.text == i18n::tr("settings.setup.values.imported-picture"));
    TEST_CHECK(rows[1].old.text == i18n::tr("settings.setup.values.none"));
    TEST_CHECK(rows[1].now.text == i18n::tr("settings.setup.values.from-the-file"));
  }

  void lockScreenWidgetsAreToldByKindNotById() {
    const std::vector<GridWidgetState> placed{
        {.id = "lockscreen-widget-a", .type = "clock", .outputName = {}, .settings = {}, .spot = {}},
        {.id = "lockscreen-widget-b", .type = "clock", .outputName = {}, .settings = {}, .spot = {}},
    };
    const auto moved = [](std::string path) {
      return setup::Change{.part = setup::Part::Desktop, .owner = "shell", .path = std::move(path), .old = 1, .now = 2};
    };
    setup::Plan plan;
    plan.changes = {
        moved("lockscreen_widgets.widget.lockscreen-login-box@DP-1.cx"),
        moved("lockscreen_widgets.widget.lockscreen-widget-a.cx"),
        moved("lockscreen_widgets.widget.lockscreen-widget-b.cx"),
    };
    const auto rows = setup::changeRows(setup::Part::Desktop, plan, {}, {}, placed);
    TEST_CHECK(rows.size() == 3);
    TEST_CHECK(std::ranges::none_of(rows, [](const setup::ChangeRow& r) { return r.name.contains("lockscreen"); }));
    TEST_CHECK(rows[0].name.contains("DP-1"));
    TEST_CHECK(rows[1].name.contains(desktop_settings::desktopWidgetTypeLabel("clock")));
    TEST_CHECK(rows[1].name != rows[2].name);
  }

  void changeListsReadWithoutTheirPage() {
    auto bar = entry("Position", {"bar", "position"}, settings::ToggleSetting{});
    bar.section = settings::SettingsSection::Bar;
    auto dock = entry("Position", {"dock", "position"}, settings::ToggleSetting{});
    dock.section = settings::SettingsSection::Dock;
    const std::vector<settings::SettingEntry> registry{
        bar, dock,
        entry("Gaps", {"andromeda", "layout", "gaps"}, settings::StepperSetting{}),
        entry("Folder", {"shell", "screenshot_directory"}, settings::ToggleSetting{}),
        entry("Theme Mode", {"theme", "mode"}, settings::SelectSetting{.options = {{"dark", "Dark", {}}}}),
        entry("UI Scale", {"accessibility", "ui_scale"}, settings::SliderSetting{1.0, 0.75, 1.5, 0.05, false}),
        entry("Corner Radius", {"shell", "corner_radius_scale"}, settings::SliderSetting{1.0, 0.0, 2.0, 0.05, false}),
    };
    const std::vector<CompositorAction> actions{{.name = "close-window", .summary = "Close window"}};
    setup::Plan plan;
    plan.changes = {
        {.part = setup::Part::Desktop, .owner = "shell", .path = "bar.position", .old = "top", .now = "left"},
        {.part = setup::Part::Desktop, .owner = "shell", .path = "dock.position", .old = "left", .now = "bottom"},
        {.part = setup::Part::Desktop, .owner = "shell", .path = "shell.screenshot_directory", .old = nullptr,
         .now = "/home/t/Shots"},
        {.part = setup::Part::Desktop, .owner = "compositor", .path = "layout.gaps", .old = 8, .now = 4},
        {.part = setup::Part::Desktop, .owner = "compositor", .path = "appearance.scheme", .old = nullptr,
         .now = "dark"},
        {.part = setup::Part::Desktop, .owner = "compositor", .path = "keybinds.Mod+Q", .old = "spawn:foot",
         .now = "close-window"},
        {.part = setup::Part::Desktop, .owner = "compositor", .path = "appearance.ui_scale", .old = 1, .now = 1.25},
        {.part = setup::Part::Desktop, .owner = "compositor", .path = "appearance.corner_scale", .old = 1.0,
         .now = 1.4},
    };
    const auto rows = setup::changeRows(setup::Part::Desktop, plan, registry, actions);
    const auto row = [&rows](std::string_view name) -> const setup::ChangeRow& {
      const auto it = std::ranges::find(rows, name, &setup::ChangeRow::name);
      TEST_CHECK(it != rows.end());
      return *it;
    };
    TEST_CHECK(row("System Bar: Position").now.text == "left" && row("Dock: Position").now.text == "bottom");
    const std::string folder = setup::listedName(registry, "shell", "shell.screenshot_directory");
    TEST_CHECK(folder.ends_with(": Folder"));
    TEST_CHECK(row(folder).now.text == "~/Shots");
    TEST_CHECK(row("Gaps").now.text == "4");
    const auto scheme = std::ranges::find(rows, "Dark", [](const setup::ChangeRow& r) { return r.now.text; });
    TEST_CHECK(scheme != rows.end());
    const setup::ChangeRow& shortcut = row("Shortcut Super+Q");
    // A command of one's own stays as it is written.
    TEST_CHECK(shortcut.now.text == "Close window" && shortcut.old.text == "spawn:foot");
    const setup::ChangeRow& size = row(i18n::tr("settings.setup.names.window-size"));
    TEST_CHECK(size.old.text == "100 %" && size.now.text == "125 %");
    TEST_CHECK(row(i18n::tr("settings.setup.names.window-corners")).now.text == "140 %");
  }

  void commandsReadWithoutTheirSyntax() {
    TEST_CHECK(setup::commandShown({.owner = "compositor", .path = "keybinds.Mod+T", .text = "spawn:foot -e htop"})
               == "foot -e htop");
    TEST_CHECK(setup::commandShown({.owner = "shell", .path = "hooks.started", .text = R"(["a","b c"])"}) == "a\nb c");
    TEST_CHECK(setup::commandShown({.owner = "shell", .path = "hooks.started", .text = "[ -f x ]"}) == "[ -f x ]");
    TEST_CHECK(setup::commandShown({.owner = "shell", .path = "plugins.auto_update", .text = "official"})
               == i18n::tr("settings.options.plugins.auto-update.official"));
    TEST_CHECK(setup::errorText({.code = "trial", .message = "A setup waits.", .hint = "Keep or undo it first."})
               == "A setup waits. Keep or undo it first.");
    TEST_CHECK(setup::errorText({.code = "exists", .message = "It exists.", .hint = "Add --force to replace it."})
               == "It exists.");
    TEST_CHECK(setup::errorText({.code = "unfinished", .message = "Stopped.", .hint = "andromeda-setup recover does it."})
               == "Stopped.");
    TEST_CHECK(setup::errorText({.code = "no-timer", .message = "No timer.",
                                 .hint = "Nothing was changed. --no-return applies without it."})
               == "No timer. Nothing was changed.");
  }

  void yourOwnFilesReadAsCountsAndSizes() {
    setup::OwnList list;
    TEST_CHECK(setup::ownSummary(list) == "None added");
    list.entries = {{.path = "~/.config/nvim", .folder = true, .files = 38, .bytes = 1'200'000},
                    {.path = "~/.bashrc", .folder = false, .files = 1, .bytes = 4'000}};
    list.bytes = 1'204'000;
    TEST_CHECK(setup::ownSummary(list) == "39 files, 1.2 MB");
    TEST_CHECK(setup::ownEntryDetail(list.entries[0]) == "38 files, 1.2 MB");
    TEST_CHECK(setup::ownEntryDetail(list.entries[1]) == "4.0 KB");

    // Over the limit the largest rows are named, as many as bring the list back under it.
    list.limit = 1'204'000;
    TEST_CHECK(setup::ownOverLimit(list).empty());
    list.limit = 1'000'000;
    TEST_CHECK(
        setup::ownOverLimit(list)
        == "Your own files are larger than 1.0 MB. To export, remove ~/.config/nvim from the list."
    );
    list.limit = 3'000;
    TEST_CHECK(setup::ownOverLimit(list).contains("remove ~/.config/nvim, ~/.bashrc from the list"));

    const setup::OwnBrings folder{.folder = true,
                                  .files = {{.path = "~/bin/a", .bytes = 1, .replaced = true},
                                            {.path = "~/bin/b", .bytes = 1, .replaced = false}}};
    TEST_CHECK(setup::ownBroughtDetail(folder) == "2 files, 1 replaces yours");
    TEST_CHECK(setup::ownBroughtDetail({.folder = true, .files = {{.path = "~/bin/a", .replaced = true}}})
               == "1 file, replaces yours");
    TEST_CHECK(setup::ownBroughtDetail({.folder = false, .files = {{.path = "~/.bashrc", .replaced = true}}})
               == "Replaces yours");
    TEST_CHECK(setup::ownFileLine(folder.files[0], "~/bin").starts_with("a: replaces yours"));
    TEST_CHECK(setup::ownBroughtSummary({
                   {.owner = "files", .own = setup::OwnBrings{.folder = true}},
                   {.owner = "files", .own = setup::OwnBrings{.folder = true}},
                   {.owner = "files", .own = setup::OwnBrings{}},
                   {.owner = "shell"},
               })
               == "2 folders, 1 file");

    const auto secret = setup::ownStays({{.owner = "files", .path = "files/home/.netrc", .reason = "secret"},
                                         {.owner = "shell", .path = "a.b", .reason = "secret"}});
    TEST_CHECK(secret.text == "1 file stays here because it holds a password.");
    TEST_CHECK(secret.lines == std::vector<std::string>{"~/.netrc"});
    const auto mixed = setup::ownStays({{.owner = "files", .path = "files/home/a", .reason = "secret"},
                                        {.owner = "files", .path = "files/home/b", .reason = "link"}});
    TEST_CHECK(mixed.text == "2 files stay here." && mixed.lines.at(1).starts_with("~/b: "));
    TEST_CHECK(setup::ownStays({}).lines.empty());
  }

  void aRestoreSaysItIsOne() {
    setup::Entry entry{.name = "Studio desk"};
    TEST_CHECK(setup::previousTitle(entry) == "Before importing Studio desk");
    TEST_CHECK(setup::keepTitle(entry) == "Keep this setup?");
    TEST_CHECK(setup::keepText(entry, 0) == "Studio desk is now in use.");
    entry.deadline = 1;
    entry.because = {"display"};
    TEST_CHECK(setup::keepText(entry, 9).contains("It changes your display settings,"));
    entry.because = {"input", "machine", "scale"};
    TEST_CHECK(setup::keepText(entry, 9).contains("your scaling, input and device settings,"));
    entry.restored = 1795000000;
    TEST_CHECK(setup::previousTitle(entry).starts_with("Before restoring the setup from "));
    TEST_CHECK(setup::keepTitle(entry) == "Keep the restored setup?");
    TEST_CHECK(setup::keepText(entry, 1).contains("returns in 1 second unless you keep it."));
    TEST_CHECK(!setup::keepText(entry, 1).contains("Studio desk"));
  }

  void onlyAnUnansweredOrUnfinishedCallMayHaveChanged() {
    for (const char* code : {"timeout", "bad-reply", "unfinished"}) {
      TEST_CHECK(setup::Error{.code = code}.mayHaveChanged());
    }
    for (const char* code : {"failed", "missing", "busy", "trial"}) {
      TEST_CHECK(!setup::Error{.code = code}.mayHaveChanged());
    }
    const setup::Error unfinished{.code = "unfinished", .message = "Two files are left.", .hint = "Run recover."};
    TEST_CHECK(setup::stoppedText(unfinished) == "Two files are left.");
    TEST_CHECK(setup::stoppedText({.code = "timeout"}) == i18n::tr("settings.setup.alerts.stopped-body"));
  }

  void changesWithoutANameComeLastAsReadablePaths() {
    const std::vector<settings::SettingEntry> registry{
        entry("Mode", {"theme", "mode"}, settings::ToggleSetting{}),
        entry("Gaps", {"andromeda", "layout", "gaps"}, settings::StepperSetting{}),
    };
    setup::Plan plan;
    plan.changes = {
        {.part = setup::Part::Look, .owner = "app.terminal", .path = "font.size", .old = 10, .now = 12},
        {.part = setup::Part::Desktop, .owner = "shell", .path = "dock.enabled", .old = true, .now = false},
        {.part = setup::Part::Look, .owner = "compositor", .path = "layout.gaps", .old = 8, .now = 4},
    };
    const auto rows = setup::changeRows(setup::Part::Look, plan, registry);
    TEST_CHECK(rows.size() == 2);
    TEST_CHECK(rows[0].known && rows[0].name == "Gaps" && rows[0].now.text == "4");
    TEST_CHECK(!rows[1].known && rows[1].name == "Terminal font size" && rows[1].old.text == "10");
  }

  void exportRowsSayWhatIsInThem() {
    setup::ExportPreview preview;
    preview.images = 1;
    preview.parts[setup::Part::Look] = {.settings = 3, .files = 1, .paths = {}};
    preview.parts[setup::Part::Desktop] = {
        .settings = 4,
        .files = 0,
        .paths = {
            {"shell", "bar.main.position"}, {"shell", "dock.position"},
            {"shell", "desktop_widgets.widget.a.type"}, {"shell", "desktop_widgets.widget.a.x"},
            {"shell", "desktop_widgets.widget.b.type"}
        }
    };
    preview.commands = {
        {.owner = "shell", .path = "hooks.started"},
        {.owner = "shell", .path = "plugins.enabled"},
        // A setting about plugins is no plugin.
        {.owner = "shell", .path = "plugins.auto_update"},
    };
    TEST_CHECK(setup::exportValue(setup::Part::Look, preview) == "Theme, 1 wallpaper");
    TEST_CHECK(setup::exportValue(setup::Part::Desktop, preview) == "System bar, dock, 2 widgets");
    TEST_CHECK(setup::exportValue(setup::Part::Command, preview) == "2 commands, 1 plugin");
    TEST_CHECK(setup::exportValue(setup::Part::Machine, preview) == "Nothing changed");
    TEST_CHECK(setup::reasonText("secret") == i18n::tr("settings.setup.reasons.secret"));
    TEST_CHECK(setup::reasonText("new\nreason") == "new\\nreason");
  }

} // namespace

TEST_MAIN(setup_words) {
  TEST_CHECK(argc == 2);
  setenv("ANDROMEDA_ASSETS_DIR", argv[1], 1);
  setenv("HOME", "/home/t", 1);
  i18n::Service::instance().init("en");
  hiddenCharactersShow();
  valuesReadAsSettingsShowsThem();
  settingsAreNamedNotPathed();
  changesWithoutANameComeLastAsReadablePaths();
  picturesAndWholeFilesReadAsWords();
  onlyAnUnansweredOrUnfinishedCallMayHaveChanged();
  exportRowsSayWhatIsInThem();
  changeListsReadWithoutTheirPage();
  lockScreenWidgetsAreToldByKindNotById();
  commandsReadWithoutTheirSyntax();
  yourOwnFilesReadAsCountsAndSizes();
  aRestoreSaysItIsOne();
  return 0;
}
