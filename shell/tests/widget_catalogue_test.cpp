#include "i18n/i18n.h"
#include "shell/desktop/desktop_widget_settings_registry.h"
#include "shell/desktop/edit/widget_catalogue.h"
#include "tests/test_check.h"

#include <algorithm>
#include <print>
#include <set>
#include <string>
#include <string_view>

namespace {

  bool isTranslated(std::string_view key) {
    const std::string value = i18n::tr(key);
    return !value.empty() && !value.starts_with("!!");
  }

  void testEveryKindHasMetadataAndFactoryType() {
    const auto& entries = desktop_edit::catalogue();
    TEST_CHECK(entries.size() == 10);

    const std::set<std::string_view> expectedKinds{"clock", "weather", "media_player",  "calendar", "battery",
                                                   "focus", "photo",   "quick_buttons", "notes",    "sysmon"};
    const auto& factorySpecs = desktop_settings::desktopWidgetTypeSpecs();
    std::set<std::string_view> factoryTypes;
    for (const auto& spec : factorySpecs) {
      factoryTypes.insert(spec.type);
    }

    // Kinds not yet wired into DesktopWidgetFactory / desktopWidgetTypeSpecs in this snapshot.
    const std::set<std::string_view> pendingFactoryTypes{"photo", "quick_buttons", "notes"};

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
      if (pendingFactoryTypes.contains(entry.type)) {
        TEST_CHECK(!factoryTypes.contains(entry.type));
      } else {
        TEST_CHECK(factoryTypes.contains(entry.type));
      }
    }
    TEST_CHECK(seen == expectedKinds);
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
    TEST_CHECK(devices.size() == 3);

    // No match.
    TEST_CHECK(desktop_edit::search("zzzznotawidget").empty());
  }

  void testAvailabilityPredicateAndCategoryFilter() {
    const auto withoutWeatherOrPhoto = [](const desktop_edit::CatalogueEntry& entry) {
      return entry.type != "weather" && entry.type != "photo";
    };
    const auto all = desktop_edit::search("", withoutWeatherOrPhoto);
    TEST_CHECK(all.size() == 8);
    TEST_CHECK(desktop_edit::search("weather", withoutWeatherOrPhoto).empty());
    TEST_CHECK(desktop_edit::search("photo", withoutWeatherOrPhoto).empty());

    const auto timeEntries = desktop_edit::filterByCategory(desktop_edit::Category::Time);
    TEST_CHECK(timeEntries.size() == 3);
    for (const auto* entry : timeEntries) {
      TEST_CHECK(entry->category == desktop_edit::Category::Time);
    }
    const auto photoEntries = desktop_edit::filterByCategory(desktop_edit::Category::Photos, withoutWeatherOrPhoto);
    TEST_CHECK(photoEntries.empty());
  }

} // namespace

int main() {
  i18n::Service::instance().init("en");
  testEveryKindHasMetadataAndFactoryType();
  testSearchIgnoresCaseAndAccents();
  testAvailabilityPredicateAndCategoryFilter();
  std::println("widget_catalogue_test: ok");
  return 0;
}
