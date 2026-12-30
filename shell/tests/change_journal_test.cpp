// The change journal: what one action changed, taking it back, and what ConfigService records and restores.

#include "bar/bar_overrides.h"
#include "bar/bar_settings.h"
#include "config/change_journal.h"
#include "config/config_service.h"
#include "dock/dock_settings.h"
#include "protocols/async_file_writer.h"
#include "shell/settings/settings_content_changes.h"
#include "widgets/placed_widgets.h"
#include "tests/test_main.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <future>
#include <print>
#include <string>
#include <unistd.h>
#include <vector>

using namespace andromeda::config;

namespace {

  int g_failures = 0;

  void expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "change_journal: FAIL: {}", message);
      ++g_failures;
    }
  }

  // The config service writes on a background thread, in order: an operation posted now runs after all of them.
  void waitForWrites() {
    std::promise<void> written;
    andromeda::runFileOpAsync([&written] {
      written.set_value();
      return true;
    });
    written.get_future().wait();
  }

  std::string number(std::int64_t value) { return storedValue(toml::value<std::int64_t>(value)); }

  SettingChange change(std::vector<std::string> path, std::string before, std::string after) {
    return {.path = std::move(path), .before = std::move(before), .after = std::move(after)};
  }

  const std::vector<std::string> kSize{"dock", "icon_size"};
  const std::vector<std::string> kEdge{"dock", "position"};

  void testMerging() {
    ChangeJournal journal;
    journal.record({change(kSize, "", number(50))}, 100'000);
    journal.record({change(kSize, number(50), number(60))}, 101'000);
    expect(journal.records().size() == 1, "one slider drag is one change");
    expect(journal.records()[0].changes[0].before.empty(), "a drag keeps the value it began at");
    expect(journal.records()[0].changes[0].after == number(60), "a drag keeps the value it ended at");

    journal.record({change(kEdge, "", storedText("left"))}, 101'500);
    expect(journal.records().size() == 2, "another setting is another change");
    journal.record({change({"andromeda", "layout.gaps"}, "", storedText("8"))}, 101'540);
    expect(
        journal.records().size() == 2 && journal.records()[1].changes.size() == 2, "one action, two files, one change"
    );

    journal.record({change(kSize, number(60), number(70))}, 200'000);
    expect(journal.records().size() == 3, "the same setting later is a new change");
    journal.record({change(kSize, number(70), number(60))}, 201'000);
    expect(journal.records().size() == 2, "a value tried and put back is no change");
    ChangeJournal tried = journal;
    tried.record({change(kSize, number(60), number(80))}, 202'000);
    expect(tried.records().size() == 3, "a change after one put back does not join an older one");
    journal.record({change({"wallpaper", "last"}, "", storedText("/a.jpg"))}, 300'000);
    expect(journal.records().size() == 2, "the wallpaper in use stays out");
  }

  void testUndo() {
    ChangeJournal journal;
    journal.record({change(kSize, "", number(50))}, 100'000);
    journal.record({change(kEdge, "", storedText("left"))}, 200'000);
    journal.record({change(kSize, number(50), number(60))}, 300'000);

    const auto writes = journal.undo(0);
    expect(
        writes.size() == 1 && writes[0].after.empty() && writes[0].before == number(60),
        "undo returns to the value before"
    );
    expect(
        journal.records().size() == 1 && journal.records()[0].changes[0].path == kEdge,
        "later changes of the value go too"
    );

    const auto again = journal.redo(400'000);
    expect(again.size() == 1 && again[0].after == number(60), "redo brings the newest value back");
    expect(!journal.canRedo(), "redo works once");
    (void)journal.undoLast();
    journal.record({change(kEdge, storedText("left"), storedText("top"))}, 500'000);
    expect(!journal.canRedo(), "a new change ends redo");
    expect(journal.undo(99).empty(), "no such change");
  }

  void testUndoInsideWhole() {
    const std::vector<std::string> bar{"bar", "second"};
    const std::vector<std::string> thickness{"bar", "second", "thickness"};
    ChangeJournal journal;
    journal.record({change(bar, "", "v = {enabled = true}")}, 100'000);
    journal.record({change(thickness, "", number(40))}, 200'000);
    ChangeJournal removed = journal;
    const std::string whole = "v = {enabled = true, thickness = 40}";
    (void)journal.undo(0, [&whole](const std::vector<std::string>&) { return std::optional(whole); });
    expect(journal.records().empty(), "an added bar takes its later changes with it");
    const auto back = journal.redo(250'000);
    expect(back.size() == 1 && back[0].after == whole, "redo brings the bar back with its later changes");
    removed.record({change(bar, "v = {enabled = true, thickness = 40}", "")}, 300'000);
    expect(removed.undo(1).empty(), "a value of a removed bar does not bring the bar back");
  }

  void testStored() {
    ChangeJournal journal;
    journal.record({change(kSize, "", number(50))}, 100'000);
    journal.record({change({"theme-overrides", "font.ui"}, storedText("Inter"), storedText("a \"b\" c"))}, 200'000);
    const toml::table table = journal.toToml();
    ChangeJournal loaded;
    loaded.load(&table, 300'000);
    expect(loaded.records() == journal.records(), "the journal reads back as written");
    loaded.load(&table, 300'000 + ChangeJournal::kMaxAge * 1000);
    expect(loaded.records().empty(), "old changes go");
    const toml::table broken = toml::parse("records = [3, {time = 1}, {time = 300, changes = [{path = []}, 2]}]");
    loaded.load(&broken, 300'000);
    expect(loaded.records().empty(), "broken records are dropped");

    ChangeJournal full;
    for (std::int64_t i = 0; i < 130; ++i) {
      full.record({change(i % 2 == 0 ? kSize : kEdge, number(i), number(i + 1))}, 1'000'000 + i * 10'000);
    }
    expect(full.records().size() == ChangeJournal::kMaxRecords, "the journal is bounded");
  }

  void testConfig() {
    ConfigService config;
    const std::vector<std::string> trash{"dock", "show_trash"};
    const bool before = dockSettings(config.config()).showTrash;
    expect(config.changeJournal().records().empty(), "a fresh start has no changes");

    expect(config.setOverride(trash, !before), "a setting writes");
    expect(config.changeJournal().records().size() == 1, "a write is a change");
    expect(dockSettings(config.config()).showTrash != before, "the setting applies");
    auto compositor = config.undoChange(0);
    expect(compositor && compositor->empty(), "undo works, nothing for the compositor");
    expect(
        dockSettings(config.config()).showTrash == before && !config.hasOverride(trash),
        "undo clears a value that was not stored"
    );
    expect(config.changeJournal().records().empty(), "undo is no change of its own");
    expect(
        config.redoChange().has_value() && dockSettings(config.config()).showTrash != before, "redo applies it again"
    );

    const std::size_t kept = config.changeJournal().records().size();
    LockscreenWidgetsConfig layout = config.config().features.get<LockscreenWidgetsConfig>();
    layout.grid.cellSize += 4;
    expect(widgets::setLockscreenWidgetsState(config, layout), "a widget layout writes");
    expect(config.changeJournal().records().size() == kept, "a widget layout is no change of a setting");

    config.noteChanges(
        {change({std::string(ConfigService::kCompositorRoot), "layout.gaps"}, storedText("8"), storedText("16"))}
    );
    compositor = config.undoChange(config.changeJournal().records().size() - 1);
    expect(
        compositor && std::ranges::contains(*compositor, std::pair<std::string, std::string>{"layout.gaps", "8"}),
        "the compositor's value goes to the caller"
    );
  }

  void testBarAndTheme() {
    ConfigService config;
    while (!config.changeJournal().records().empty()) {
      if (!config.undoChange(0)) {
        expect(false, "every change can be taken back");
        break;
      }
    }
    expect(createBarOverride(config, "second"), "bar added");
    const auto hasBar = [&config] { return std::ranges::contains(bars(config.config()), "second", &BarConfig::name); };
    expect(hasBar(), "the new bar is there");
    expect(
        !config.changeJournal().records().empty() && config.undoChange(config.changeJournal().records().size() - 1),
        "a new bar can be taken back"
    );
    expect(!hasBar(), "undo removes the bar whole");
    expect(config.redoChange().has_value() && hasBar(), "redo brings the bar back");
    expect(deleteBarOverride(config, "second") && !hasBar(), "bar removed");

    const std::vector<std::string> font{std::string(ConfigService::kThemeOverridesRoot), "font.ui"};
    expect(config.setOverride(font, std::string("Inter")), "theme value writes");
    expect(config.hasOverride(font), "theme value stored");
    expect(config.undoChange(config.changeJournal().records().size() - 1).has_value(), "theme undo");
    expect(!config.hasOverride(font), "theme value gone");
  }

  void testDescribe() {
    settings::SettingEntry size;
    size.section = settings::SettingsSection::Dock;
    size.title = "Icon size";
    size.path = kSize;
    settings::SliderSetting slider{60, 24, 96, 1, true};
    slider.valueSuffix = "px";
    size.control = slider;
    settings::SettingEntry sizeByDefault = size;
    slider.value = 48;
    sizeByDefault.control = slider;

    const std::vector registry{size};
    const std::vector defaults{sizeByDefault};
    const auto text = settings::describeChange({.changes = {change(kSize, "", number(60))}}, registry, defaults);
    expect(text.title == "Icon size" && text.page == "desktop-dock", "a change has its row's name and page");
    expect(text.before == "48 px" && text.after == "60 px", "values read as the row shows them");

    settings::SettingEntry hours;
    hours.section = settings::SettingsSection::Shell;
    hours.path = {"shell", "time_format"};
    hours.control = settings::TextSetting{};
    const std::vector clock{hours};
    const auto time =
        settings::describeChange({.changes = {change(hours.path, "", storedText("{:%I:%M %p}"))}}, clock, clock);
    expect(time.before.find('%') == std::string::npos && time.after.ends_with('M'), "a clock format reads as a time");

    const auto tap = settings::describeChange(
        {.changes = {change({"andromeda", "input.touchpad.tap"}, storedText("true"), storedText("false"))}}, registry,
        defaults
    );
    expect(
        tap.page == "mouse" && tap.before != tap.after && !tap.before.empty(), "a hand-drawn row has a name and values"
    );
    const auto bar =
        settings::describeChange({.changes = {change({"bar", "second"}, "", "v = {}")}}, registry, defaults);
    expect(bar.page == "bar" && bar.before.empty() && !bar.after.empty(), "a bar comes as a whole");
    const auto unknown =
        settings::describeChange({.changes = {change({"shell", "some_key"}, "", number(3))}}, registry, defaults);
    expect(unknown.title == "Some key" && unknown.after == "3", "an unknown setting still reads");
  }

} // namespace

TEST_MAIN(change_journal) {
  testMerging();
  testUndo();
  testUndoInsideWhole();
  testStored();
  testDescribe();

  const auto root = std::filesystem::temp_directory_path() / ("andromeda-change-journal-" + std::to_string(::getpid()));
  std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);
  testConfig();
  waitForWrites();
  {
    const ConfigService again;
    expect(!again.changeJournal().records().empty(), "changes last over a restart");
  }
  testBarAndTheme();
  waitForWrites();
  std::filesystem::remove_all(root);

  if (g_failures == 0) {
    std::println("change_journal: all tests passed");
  }
  return g_failures == 0 ? 0 : 1;
}
