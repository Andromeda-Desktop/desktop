// The card behind the stats pill: the word for the processor's temperature, and which apps it names, in which order.

#include "shell/stats/stats_card.h"

#include "tests/test_check.h"

#include <string>

int main() {
  using namespace stats_card;

  TEST_CHECK(heat(54.0) == Heat::Cool);
  TEST_CHECK(heat(59.4) == Heat::Cool);
  TEST_CHECK(heat(59.6) == Heat::Warm); // it shows as 60°
  TEST_CHECK(heat(79.4) == Heat::Warm);
  TEST_CHECK(heat(80.0) == Heat::Hot);

  const std::vector<ActivityRow> rows{
      {.key = "service", .memoryBytes = 900},
      {.key = "files", .appId = "files", .memoryBytes = 180},
      {.key = "window", .hasWindow = true, .memoryBytes = 420},
      {.key = "browser", .appId = "browser", .memoryBytes = 3100},
      {.key = "small", .appId = "small", .memoryBytes = 10},
  };
  const auto most = mostMemory(rows, 3);
  TEST_CHECK(most.size() == 3);
  TEST_CHECK(most[0]->key == "browser" && most[1]->key == "window" && most[2]->key == "files");
  TEST_CHECK(mostMemory(std::vector<ActivityRow>{rows[0]}, 3).empty());
}
