#include "async_file_wait.h"
#include "config/state_store.h"
#include "shell/captions/captions_places.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <filesystem>
#include <string>

TEST_MAIN(captions_places) {
  using captions_places::kStateKey;
  using captions_places::kStateOwner;
  using captions_places::Place;

  const auto dir = std::filesystem::temp_directory_path()
      / ("noctalia-captions-places-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  const auto path = dir / "state.toml";

  // Where the panel was dragged to on each connector is still there after the shell starts again.
  {
    StateStore store(path);
    store.load();
    std::string places;
    places = captions_places::with(places, "eDP-1", {.left = 120, .bottom = 40});
    TEST_CHECK(store.setString(kStateOwner, kStateKey, places));
    places = captions_places::with(places, "DP-2", {.left = 5, .bottom = 6});
    places = captions_places::with(places, "eDP-1", {.left = 300, .bottom = 70});
    TEST_CHECK(store.setString(kStateOwner, kStateKey, places));
    TEST_CHECK(waitFileWritten(path));
  }
  StateStore loaded(path);
  loaded.load();
  const std::string places = loaded.stringValue(kStateOwner, kStateKey).value_or("");
  TEST_CHECK((captions_places::read(places, "eDP-1") == Place{.left = 300, .bottom = 70}));
  TEST_CHECK((captions_places::read(places, "DP-2") == Place{.left = 5, .bottom = 6}));
  TEST_CHECK(!captions_places::read(places, "HDMI-A-1").has_value());

  removeTree(dir);
  return 0;
}
