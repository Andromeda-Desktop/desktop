// Search reaches every page and the rows pages draw by hand, best match first.
#include "i18n/i18n.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_search.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {

  using namespace settings;

  std::string idOf(const SearchResult& result) {
    if (const auto* place = std::get_if<PlaceHit>(&result)) {
      return settingsPlaceId(*place->place);
    }
    return settingEntryKey(*std::get<SearchHit>(result).entry);
  }

} // namespace

TEST_MAIN(settings_search) {
  TEST_CHECK(argc == 2);
  // The shell's own assets, with a German of one word.
  namespace fs = std::filesystem;
  const fs::path shipped = fs::absolute(argv[1]);
  const fs::path assets = fs::temp_directory_path() / ("settings-search-" + std::to_string(getpid()));
  fs::create_directories(assets / "translations");
  for (const char* name : {"emoji.json", "fonts", "translations/en.json"}) {
    fs::create_symlink(shipped / name, assets / name);
  }
  std::ofstream(assets / "translations" / "de.json") << R"({"settings": {"pages": {"wifi": "Funknetz"}}})";
  setenv("ANDROMEDA_ASSETS_DIR", assets.c_str(), 1);
  i18n::Service::instance().init("en");
  const Config config{};
  const auto registry = buildSettingsRegistry(config, nullptr);
  const auto first = [&](std::string_view text) {
    const auto results = searchSettings(registry, config, text);
    return results.empty() ? std::string{} : idOf(results.front());
  };

  std::set<std::string> ids;
  for (const auto& place : settingsPlaces()) {
    TEST_CHECK(settingsPartFromId(place.part) != nullptr && settingsPartFromId(place.part)->id == place.part);
    // A missing key reads back as itself.
    TEST_CHECK(place.label.empty() || settingsPlaceTitle(place) != place.label);
    const std::string id = settingsPlaceId(place);
    TEST_CHECK(ids.insert(id).second);
    TEST_CHECK(settingsPlaceFromId(id) == &place);
  }

  // Every page is found by its name, before any row on it.
  for (const auto& page : settingsPages()) {
    const std::string name = i18n::tr(settingsPageLabelKey(page));
    // A page of several parts opens at the first of them.
    const SettingsPlace* place = settingsPlaceFromId(first(name));
    if (place == nullptr || !place->label.empty() || settingsPartFromId(place->part)->page != page.id) {
      std::fprintf(stderr, "FAIL: \"%s\" finds \"%s\" first\n", name.c_str(), first(name).c_str());
      return 1;
    }
  }

  struct Case {
    std::string_view text;
    std::string_view id;
  };
  for (const auto& [text, id] : {
           Case{"wifi", "place:wifi"},
           Case{"resolution", "place:displays/settings.displays.resolution"},
           Case{"touchpad", "place:mouse"},
           Case{"printers", "place:printers"},
           Case{"time zone", "place:date-time/settings.datetime.timezone"},
           Case{"web browser", "place:default-apps/settings.default-apps.web-browser"},
           Case{"microphone", "place:sound/settings.sound.input"},
           Case{"hostname", "place:about/settings.about.rename"},
           Case{"magnification", "dock.magnification"},
           Case{"dock position", "dock.position"},
           Case{"bar", "place:bar"},
           Case{"top bar", "place:bar"},
       }) {
    if (first(text) != id) {
      std::fprintf(
          stderr, "FAIL: \"%s\" finds \"%s\" first, not \"%s\"\n", std::string(text).c_str(), first(text).c_str(),
          std::string(id).c_str()
      );
      return 1;
    }
  }
  TEST_CHECK(searchSettings(registry, config, "zzqqxx").empty());
  TEST_CHECK(matchPlaces("").empty());

  // The words are kept from one search to the next, and read again when the language changes.
  TEST_CHECK(matchPlaces("funknetz").empty());
  i18n::Service::instance().setLanguage("de");
  TEST_CHECK(matchPlaces("funknetz").size() == 1 && first("funknetz") == "place:wifi");
  i18n::Service::instance().setLanguage("en");
  TEST_CHECK(matchPlaces("funknetz").empty());
  fs::remove_all(assets);
  return 0;
}
