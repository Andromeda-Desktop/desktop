#include "shell/osd/screen_flash.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <vector>

// However fast alerts come, no second holds a third flash: three per second can start a seizure.
TEST_MAIN(screen_flash_limit) {
  using namespace std::chrono_literals;
  const std::chrono::steady_clock::time_point start{std::chrono::hours(1)};

  FlashLimit limit;
  std::vector<std::chrono::steady_clock::time_point> flashed;
  for (auto at = start; at < start + 10s; at += 7ms) {
    if (limit.admit(at)) {
      flashed.push_back(at);
    }
  }
  for (std::size_t i = 2; i < flashed.size(); ++i) {
    TEST_CHECK(flashed[i] - flashed[i - 2] >= 1s);
  }
  // It does not go quiet either: two each second.
  TEST_CHECK(flashed.size() >= 18 && flashed.size() <= 20);

  FlashLimit calm;
  TEST_CHECK(calm.admit(start));
  // A second alert while the first flash still shows makes no second one.
  TEST_CHECK(!calm.admit(start + 50ms));
  TEST_CHECK(calm.admit(start + 2s));
  return 0;
}
