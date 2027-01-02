#include "config/config_types.h"
#include "i18n/i18n.h"
#include "shell/desktop/clock_model.h"
#include "shell/desktop/desktop_widget_settings_registry.h"
#include "shell/desktop/widget_catalogue.h"
#include "shell/desktop/desktop_widget_looks.h"
#include "shell/editor/widget_style.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <print>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

  using desktop_edit::styleSpecs;
  using desktop_edit::WidgetSettings;
  using settings::WidgetControlKind;
  using settings::WidgetSettingSpec;

  const Config kConfig;

  const WidgetSettingSpec* find(const std::vector<WidgetSettingSpec>& specs, std::string_view key) {
    const auto it = std::ranges::find(specs, key, [](const auto& spec) { return std::string_view(spec.schema.key); });
    return it == specs.end() ? nullptr : &*it;
  }

  void testEveryRowHasAName() {
    for (const desktop_edit::CatalogueEntry& entry : desktop_edit::catalogue()) {
      std::set<std::string> names;
      for (const WidgetSettingSpec& spec : styleSpecs(entry.type, entry.newSettings, kConfig)) {
        // Two rows of one name cannot be told apart.
        TEST_CHECK(names.insert(i18n::tr(spec.labelKey)).second);
        TEST_CHECK(spec.literalLabel.empty() == !spec.labelKey.empty());
        TEST_CHECK(!i18n::tr(spec.labelKey).starts_with("!!"));
        for (const auto& option : spec.options) {
          TEST_CHECK(spec.literalLabels || !i18n::tr(option.labelKey).starts_with("!!"));
        }
      }
      // What a new widget starts with is a setting it has.
      const auto known = desktop_settings::desktopWidgetSettingSchema(entry.type);
      for (const auto& [key, value] : entry.newSettings) {
        TEST_CHECK(std::ranges::contains(known, key, &andromeda::config::schema::WidgetSettingField::key));
      }
    }
  }

  void testClockHasEverythingItsModelReads() {
    const auto specs = styleSpecs("clock", {}, kConfig);
    for (const std::string_view key : {"size", "face", "weight", "width", "material", "frost", "behind", "stacked", "date"}) {
      TEST_CHECK(find(specs, key) != nullptr);
    }
    TEST_CHECK(find(specs, "face")->options.size() == desktop_clock::faces().size());
    // Only glass is clear or frosted.
    TEST_CHECK(find(styleSpecs("clock", {{"material", std::string("solid")}}, kConfig), "frost") == nullptr);

    // What a row shows for a clock that has no such setting is what the clock draws.
    const desktop_clock::Settings drawn = desktop_clock::settingsFrom({});
    TEST_CHECK(std::get<double>(find(specs, "size")->schema.defaultValue) == static_cast<double>(drawn.size));
    TEST_CHECK(std::get<bool>(find(specs, "behind")->schema.defaultValue) == drawn.behind);
    TEST_CHECK(std::get<bool>(find(specs, "date")->schema.defaultValue) == drawn.date);
    TEST_CHECK(std::get<bool>(find(specs, "stacked")->schema.defaultValue) == drawn.stacked);

    // Each face has its own range, and a face without a width axis or with one weight no row for it.
    for (const desktop_clock::Face& face : desktop_clock::faces()) {
      const auto own = styleSpecs("clock", {{"face", std::string(face.id)}}, kConfig);
      const WidgetSettingSpec* weight = find(own, "weight");
      TEST_CHECK((weight != nullptr) == (face.weightMax > face.weightMin));
      if (weight != nullptr) {
        TEST_CHECK(std::get<std::int64_t>(weight->schema.defaultValue) == face.weight);
        TEST_CHECK(weight->schema.maxValue == static_cast<double>(face.weightMax));
        TEST_CHECK(face.weight >= *weight->schema.minValue);
      }
      TEST_CHECK((find(own, "width") != nullptr) == (face.widthMax > 0));
    }

    // The analog clock is another widget: the glass clock's settings do nothing for it.
    const auto analog = styleSpecs("clock", {{"clock_style", std::string("analog")}}, kConfig);
    TEST_CHECK(find(analog, "size") == nullptr && find(analog, "show_seconds") != nullptr);
  }

  void testANewFaceShowsAsItWasDrawn() {
    const WidgetSettings heavy{{"face", std::string("light")}, {"weight", std::int64_t{900}}, {"size", 120.0}};
    const WidgetSettings changed = desktop_edit::withSetting("clock", heavy, "face", std::string("serif"));
    TEST_CHECK(!changed.contains("weight") && std::get<std::string>(changed.at("face")) == "serif");
    TEST_CHECK(std::get<double>(changed.at("size")) == 120.0);
    // Another widget keeps what it has.
    const WidgetSettings label = desktop_edit::withSetting("label", {{"width", 3.0}}, "face", std::string("x"));
    TEST_CHECK(label.contains("width"));
  }

  void testCardsOfferOnlyWhatTheyRead() {
    TEST_CHECK(styleSpecs("weather", {}, kConfig).empty());
    TEST_CHECK(styleSpecs("calendar", {}, kConfig).empty());
    TEST_CHECK(styleSpecs("battery", {}, kConfig).empty());
    const auto music = styleSpecs("media_player", {}, kConfig);
    TEST_CHECK(music.size() == 1 && music.front().schema.key == "hide_when_no_media");

    // One photo is a file; an album is a folder.
    TEST_CHECK(find(styleSpecs("photo", {}, kConfig), "path")->control == WidgetControlKind::File);
    TEST_CHECK(
        find(styleSpecs("photo", {{"show", std::string("album")}}, kConfig), "path")->control
        == WidgetControlKind::Folder
    );
    TEST_CHECK(find(styleSpecs("photo", {}, kConfig), "crop") == nullptr);

    // A note is chosen only where one note shows.
    TEST_CHECK(styleSpecs("phone", {}, kConfig).empty() && styleSpecs("recent_files", {}, kConfig).empty());
    TEST_CHECK(find(styleSpecs("countdown", {}, kConfig), "date")->control == WidgetControlKind::Date);
    TEST_CHECK(styleSpecs("nepali_calendar", {}, kConfig).size() == 1);
    // The field shows the name the list has.
    const auto todo = styleSpecs("todo", {}, kConfig);
    TEST_CHECK(todo.size() == 1 && std::get<std::string>(todo.front().schema.defaultValue) == "To-do");
    const auto notes = styleSpecs("notes", {}, kConfig);
    TEST_CHECK(find(notes, "show")->options.size() == 3);
    TEST_CHECK(find(notes, "path")->control == WidgetControlKind::File && find(notes, "path")->visibleWhen.has_value());

    const auto zones = styleSpecs("world_clock", {}, kConfig);
    TEST_CHECK(zones.size() == 3 && find(zones, "zone")->options.front().value.empty());

    const auto quick = styleSpecs("quick", {}, kConfig);
    TEST_CHECK(quick.size() == 1 && quick.front().options.size() > 5);
  }

  void testTheSixOldWidgetsAreSetHere() {
    TEST_CHECK(find(styleSpecs("sticker", {}, kConfig), "image_path") != nullptr);
    TEST_CHECK(find(styleSpecs("label", {}, kConfig), "title") != nullptr);
    TEST_CHECK(find(styleSpecs("button", {}, kConfig), "command") != nullptr);
    TEST_CHECK(find(styleSpecs("volume", {}, kConfig), "device") != nullptr);
    TEST_CHECK(find(styleSpecs("audio_visualizer", {}, kConfig), "bands") != nullptr);
    // Drawn as cards they have no look of their own to set; one saved with a look keeps it and its settings.
    for (const std::string_view type : {"label", "button", "volume"}) {
      TEST_CHECK(find(styleSpecs(type, {}, kConfig), "font_family") == nullptr);
      TEST_CHECK(find(styleSpecs(type, {{"font_family", std::string("Serif")}}, kConfig), "font_family") != nullptr);
    }
    TEST_CHECK(desktop_widgets::drawsCard("label", {{"title", std::string("A")}, {"opacity", 1.0}}));
    TEST_CHECK(!desktop_widgets::drawsCard("label", {{"opacity", 0.5}}));
    TEST_CHECK(!desktop_widgets::drawsCard("volume", {{"fill_color", std::string("primary")}}));
    TEST_CHECK(desktop_widgets::drawsCard("weather", {{"color", std::string("primary")}}));
    TEST_CHECK(find(styleSpecs("fancy_audio_visualizer", {}, kConfig), "visualization_mode") != nullptr);
  }

  void testAPrivateWidgetIsHiddenUntilItsSwitchIsOn() {
    std::set<std::string_view> hidden;
    for (const desktop_edit::CatalogueEntry& entry : desktop_edit::catalogue()) {
      GridWidgetState widget;
      widget.type = std::string(entry.type);
      const auto specs = desktop_edit::lockStyleSpecs(widget, kConfig);
      const WidgetSettingSpec* shown = find(specs, desktop_edit::kShowLocked);
      const bool isHidden = desktop_edit::hiddenOnLock(entry.type, widget.settings);
      TEST_CHECK(isHidden == (shown != nullptr));
      if (!isHidden) {
        continue;
      }
      hidden.insert(entry.type);
      TEST_CHECK(shown == &specs.front() && shown->schema.defaultValue == WidgetSettingValue{false});
      const std::string key(desktop_edit::kShowLocked);
      TEST_CHECK(desktop_edit::hiddenOnLock(entry.type, {{key, false}}));
      TEST_CHECK(desktop_edit::hiddenOnLock(entry.type, {{key, std::string("true")}}));
      TEST_CHECK(!desktop_edit::hiddenOnLock(entry.type, {{key, true}}));
      TEST_CHECK(find(styleSpecs(widget, kConfig), key) == nullptr);
    }
    TEST_CHECK(hidden == (std::set<std::string_view>{"calendar", "notes", "phone", "recent_files", "todo"}));
  }

} // namespace

TEST_MAIN(widget_style) {
  i18n::Service::instance().init("en");
  testAPrivateWidgetIsHiddenUntilItsSwitchIsOn();
  testEveryRowHasAName();
  testClockHasEverythingItsModelReads();
  testANewFaceShowsAsItWasDrawn();
  testCardsOfferOnlyWhatTheyRead();
  testTheSixOldWidgetsAreSetHere();
  std::println("widget_style_test: ok");
  return 0;
}
