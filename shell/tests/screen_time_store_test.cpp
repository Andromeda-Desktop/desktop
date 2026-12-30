// A damaged screen time history: the good entries stay, and the next save keeps the old file as it was.

#include "system/screen_time_service.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "util/file_utils.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <unistd.h>

TEST_MAIN(screen_time_store) {
  const auto root = std::filesystem::temp_directory_path() / ("andromeda-screen-time-" + std::to_string(::getpid()));
  ::setenv("ANDROMEDA_STATE_HOME", root.c_str(), 1);
  const auto file = std::filesystem::path(FileUtils::stateDir()) / "screen_time.json";
  std::filesystem::create_directories(file.parent_path());
  const auto textOf = [](const std::filesystem::path& path) {
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  const std::string mixed = R"({"2000-01-01":{"apps":{"editor":60,"viewer":"long"}},"2000-01-02":7})";
  std::ofstream(file) << mixed;

  ScreenTimeService service;
  service.initialize(nullptr);
  TEST_CHECK(textOf(file) == mixed); // reading moves nothing
  service.shutdown();                // the new day is a change to save

  TEST_CHECK(textOf(file.string() + ".broken") == mixed);
  const auto saved = nlohmann::json::parse(textOf(file));
  TEST_CHECK(saved.at("2000-01-01").at("apps").at("editor") == 60);
  TEST_CHECK(!saved.at("2000-01-01").at("apps").contains("viewer") && !saved.contains("2000-01-02"));

  // Reset leaves nothing of the old history in the folder.
  std::ofstream(file.string() + ".bad") << mixed;
  service.clearAll();
  const auto cleared = [&] {
    return std::distance(std::filesystem::directory_iterator(file.parent_path()), {}) == 1
        && !textOf(file).contains("2000-01-01");
  };
  // Both happen on other threads.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!cleared() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  TEST_CHECK(cleared());

  std::filesystem::remove_all(root);
  return 0;
}
