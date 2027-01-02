#include "i18n/i18n.h"
#include "shell/desktop/desktop_widget_settings_registry.h"
#include "shell/desktop/widget_catalogue.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cmath>
#include <print>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace {

  bool isTranslated(std::string_view key) {
    const std::string value = i18n::tr(key);
    return !value.empty() && !value.starts_with("!!");
  }

  void testEveryKindHasMetadataAndFactoryType() {
    const auto& entries = desktop_edit::catalogue();
    TEST_CHECK(entries.size() == 25);

    const std::set<std::string_view> expectedKinds{
        "clock",  "weather", "media_player", "calendar", "battery",          "focus",
        "photo",  "quick",   "notes",        "sysmon",   "audio_visualizer", "fancy_audio_visualizer",
        "button", "label",   "sticker",      "volume",   "month",            "world_clock",
        "system", "todo",    "nepali_calendar", "countdown", "phone",          "recent_files",
        "words",
    };
    // Every kind that the desktop can draw is in the gallery.
    const auto& factorySpecs = desktop_settings::desktopWidgetTypeSpecs();
    std::set<std::string_view> factoryTypes;
    for (const auto& spec : factorySpecs) {
      factoryTypes.insert(spec.type);
    }

    std::set<std::string_view> seen;
    std::set<desktop_edit::Category> seenCategories;
    for (const auto& entry : entries) {
      TEST_CHECK(seen.insert(entry.type).second);
      TEST_CHECK(!entry.sizes.empty());
      TEST_CHECK(std::ranges::contains(entry.sizes, entry.defaultSize));
      TEST_CHECK(isTranslated(entry.nameKey));
      TEST_CHECK(isTranslated(desktop_edit::categoryNameKey(entry.category)));
      seenCategories.insert(entry.category);
      TEST_CHECK(!entry.searchWordKeys.empty());
      for (const std::string_view wordKey : entry.searchWordKeys) {
        TEST_CHECK(isTranslated(wordKey));
      }
      for (const desktop_edit::CatalogueVariant& variant : entry.variants) {
        TEST_CHECK(isTranslated(variant.nameKey));
        TEST_CHECK(!variant.settings.empty());
      }
      TEST_CHECK(factoryTypes.contains(entry.type));
    }
    TEST_CHECK(seen == expectedKinds);
    TEST_CHECK(std::ranges::includes(seen, factoryTypes));
    TEST_CHECK(seenCategories.size() == 6);
  }

  void testSearchIgnoresCaseAndAccents() {
    TEST_CHECK(desktop_edit::foldQuery("Météo") == "meteo");
    TEST_CHECK(desktop_edit::foldQuery("e\u0301clair") == "eclair");
    TEST_CHECK(desktop_edit::foldQuery("ÜBER") == "uber");
    TEST_CHECK(desktop_edit::foldQuery("İSTANBUL") == "istanbul");
    TEST_CHECK(desktop_edit::foldQuery("Straße") == "strasse");

    const auto all = desktop_edit::search("");
    TEST_CHECK(all.size() == desktop_edit::catalogue().size());
    TEST_CHECK(desktop_edit::search("   ").size() == desktop_edit::catalogue().size());

    // Name match ignoring case and accents.
    const auto weather = desktop_edit::search("WÉÀTHÉR");
    TEST_CHECK(weather.size() == 1 && weather[0]->type == "weather");

    // Decomposed accent matching.
    const auto focus = desktop_edit::search("fo\u0301cus");
    TEST_CHECK(focus.size() == 1 && focus[0]->type == "focus");

    // Search word match (not in widget name).
    const auto pomodoro = desktop_edit::search("POMODORO");
    TEST_CHECK(pomodoro.size() == 1 && pomodoro[0]->type == "focus");

    const auto album = desktop_edit::search("album");
    TEST_CHECK(std::ranges::any_of(album, [](const auto* e) { return e->type == "media_player"; }));
    TEST_CHECK(std::ranges::any_of(album, [](const auto* e) { return e->type == "photo"; }));

    // Multi-word query requires every word.
    const auto musicAlbum = desktop_edit::search("music album");
    TEST_CHECK(musicAlbum.size() == 1 && musicAlbum[0]->type == "media_player");

    // Category match.
    const auto devices = desktop_edit::search("devices");
    TEST_CHECK(devices.size() == 7);

    // No match.
    TEST_CHECK(desktop_edit::search("zzzznotawidget").empty());
  }

  void testAvailabilityPredicateAndCategoryFilter() {
    const auto withoutWeatherOrPhoto = [](const desktop_edit::CatalogueEntry& entry) {
      return entry.type != "weather" && entry.type != "photo";
    };
    const auto all = desktop_edit::search("", withoutWeatherOrPhoto);
    TEST_CHECK(all.size() == 23);
    TEST_CHECK(desktop_edit::search("weather", withoutWeatherOrPhoto).empty());
    // The sticker is found by its category.
    const auto photos = desktop_edit::search("photo", withoutWeatherOrPhoto);
    TEST_CHECK(photos.size() == 1 && photos[0]->type == "sticker");

    const auto timeEntries = desktop_edit::filterByCategory(desktop_edit::Category::Time);
    TEST_CHECK(timeEntries.size() == 7);
    for (const auto* entry : timeEntries) {
      TEST_CHECK(entry->category == desktop_edit::Category::Time);
    }
    const auto photoEntries = desktop_edit::filterByCategory(desktop_edit::Category::Photos, withoutWeatherOrPhoto);
    TEST_CHECK(photoEntries.size() == 1 && photoEntries[0]->type == "sticker");
  }

  void testACardKeepsTheShapeOfADesign() {
    const auto fit = [](std::string type, float width, float height) {
      GridWidgetState widget;
      widget.type = std::move(type);
      const auto size = desktop_edit::fitShape(widget, {width, height});
      TEST_CHECK(size.width <= width + 0.01F && size.height <= height + 0.01F);
      // What fits once fits as it is.
      const auto again = desktop_edit::fitShape(widget, size);
      TEST_CHECK(std::abs(again.width - size.width) < 0.01F && std::abs(again.height - size.height) < 0.01F);
      return size;
    };
    const auto square = fit("month", 300.0F, 270.0F);
    TEST_CHECK(square.width == 270.0F && square.height == 270.0F);
    const auto wide = fit("month", 420.0F, 210.0F);
    TEST_CHECK(std::abs(wide.width / wide.height - 336.0F / 160.0F) < 0.01F && wide.width == 420.0F);
    const auto free = fit("sysmon", 500.0F, 90.0F);
    TEST_CHECK(free.width == 500.0F && free.height == 90.0F);
  }

  // A saved sticker or photo stays whole; a new sticker starts behind what is in front in the wallpaper.
  void testWhatStandsBehindTheWallpapersSubject() {
    const auto stands = [](std::string type, decltype(GridWidgetState::settings) settings) {
      return desktop_edit::standsBehind({.type = std::move(type), .settings = std::move(settings)});
    };
    TEST_CHECK(!stands("sticker", {}) && !stands("photo", {}));
    TEST_CHECK(stands("sticker", desktop_edit::entryOf("sticker")->newSettings));
    TEST_CHECK(!stands("photo", desktop_edit::entryOf("photo")->newSettings));
    TEST_CHECK(stands("photo", {{"behind", true}}) && !stands("sticker", {{"behind", false}}));
    TEST_CHECK(stands("words", {}) && !stands("words", {{"behind", false}}));
    TEST_CHECK(!stands("month", {{"behind", true}}));
  }

} // namespace

TEST_MAIN(widget_catalogue) {
  i18n::Service::instance().init("en");
  testEveryKindHasMetadataAndFactoryType();
  testSearchIgnoresCaseAndAccents();
  testAvailabilityPredicateAndCategoryFilter();
  testACardKeepsTheShapeOfADesign();
  testWhatStandsBehindTheWallpapersSubject();
  std::println("widget_catalogue_test: ok");
  return 0;
}
