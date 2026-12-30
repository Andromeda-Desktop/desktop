#include "shell/desktop_layer/desktop_icon_places.h"
#include "tests/async_file_wait.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <string>

TEST_MAIN(desktop_icon_places) {
  namespace places = desktop_icon_places;
  const auto dir = std::filesystem::temp_directory_path() / "desktop_icon_places_test";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  const auto file = dir / "desktop-icons.json";
  const auto textOf = [](const std::filesystem::path& path) {
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };

  // What a newer version wrote stays when an icon is moved.
  std::ofstream(file) << R"({"sort":"name","DP-2":{"z":[1,1]},)"
                         R"("DP-1":{"a":[0,0,5,6,"big"],"b":[1,0,7,8],"c":{"group":2},"d":[2,2,0,0,true]}})";
  auto held = places::read(file, "DP-1");
  TEST_CHECK(held.slots.size() == 3 && held.freeAt.size() == 3);
  held.slots["a"] = {.column = 3, .row = 1};
  held.freeAt.erase("d");
  places::write(file, "DP-1", held);
  TEST_CHECK(waitWritesLanded());
  const auto saved = nlohmann::json::parse(textOf(file));
  TEST_CHECK(saved.at("sort") == "name" && saved.at("DP-2").at("z") == nlohmann::json::array({1, 1}));
  TEST_CHECK(saved.at("DP-1").at("a") == nlohmann::json::parse(R"([3,1,5.0,6.0,"big"])"));
  TEST_CHECK(saved.at("DP-1").at("c").at("group") == 2);
  TEST_CHECK(saved.at("DP-1").at("d") == nlohmann::json::parse("[2,2,null,null,true]"));
  TEST_CHECK(!std::filesystem::exists(file.string() + ".broken"));

  // A file that is not the places of icons is kept before it is replaced.
  const std::string other = R"({"DP-1":[["a",0,0]]})";
  std::ofstream(file, std::ios::trunc) << other;
  places::write(file, "DP-1", held);
  TEST_CHECK(waitWritesLanded());
  TEST_CHECK(textOf(file.string() + ".broken") == other);
  TEST_CHECK(places::read(file, "DP-1").slots == held.slots);

  // Over the limit, places of files that are gone go; a file that is there keeps its place.
  places::Places many;
  for (std::size_t i = 0; i < places::kMostPlaces + 2; ++i) {
    many.slots["f" + std::to_string(100'000 + i)] = {.column = 0, .row = 0};
  }
  many.freeAt["f100001"] = {1.0F, 1.0F};
  places::trim(many, {"f100000"});
  TEST_CHECK(many.slots.size() == places::kMostPlaces && many.slots.contains("f100000"));
  TEST_CHECK(!many.slots.contains("f100001") && !many.slots.contains("f100002") && many.freeAt.empty());

  std::filesystem::remove_all(dir);
  return EXIT_SUCCESS;
}
