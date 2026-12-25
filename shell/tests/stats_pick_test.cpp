// What the stats pill says: the user's values in their order, short, and with the same padding at both ends.

#include "shell/live_activity/stats_pick.h"

#include "tests/test_check.h"

int main() {
  using namespace stats_pick;
  using Keys = std::vector<std::string>;
  using Metrics = std::vector<Metric>;

  TEST_CHECK(parse(Keys{"cpu", "memory", "cpu_temperature"}) == (Metrics{Metric::Cpu, Metric::Memory, Metric::CpuTemperature}));
  TEST_CHECK(parse(Keys{"gpu", "cpu"}) == (Metrics{Metric::Gpu, Metric::Cpu})); // their order
  TEST_CHECK(parse(Keys{"cpu", "cpu", "fan", "memory"}) == (Metrics{Metric::Cpu, Metric::Memory}));
  TEST_CHECK(parse(Keys{"cpu", "memory", "network", "gpu"}).size() == kMost);
  TEST_CHECK(parse(Keys{}).empty());
  for (const Name& name : kNames) {
    TEST_CHECK(keyOf(name.metric) == name.key);
  }

  // A frame rate is only offered for the set that shows with a game.
  TEST_CHECK(names(true).size() == names(false).size() + 1);
  TEST_CHECK(std::ranges::none_of(names(false), [](const Name& name) { return name.metric == Metric::FrameRate; }));
  TEST_CHECK(text(Metric::FrameRate, Reading{.frameRate = 143.6}) == "144fps");
  TEST_CHECK(split("144fps") == std::pair(std::string("144"), std::string("fps")));
  TEST_CHECK(!level(Metric::FrameRate, Reading{.frameRate = 143.6}).has_value());

  const Reading reading{
      .cpu = 12.4,
      .memoryUsedMb = 24 * 1024 + 300,
      .memoryTotalMb = 31 * 1024,
      .cpuTemperature = 53.6,
      .gpu = std::nullopt,
      .gpuTemperature = std::nullopt,
      .networkBytesPerSecond = 3'420'000.0,
  };
  TEST_CHECK(text(Metric::Cpu, reading) == "12%");
  TEST_CHECK(text(Metric::Memory, reading) == "24G");
  TEST_CHECK(text(Metric::CpuTemperature, reading) == "54°");
  TEST_CHECK(text(Metric::Network, reading) == "3.4M");
  TEST_CHECK(!text(Metric::Gpu, reading).has_value()); // a sleeping card says nothing
  TEST_CHECK(percent(100.4) == "100%" && percent(-1.0) == "0%");
  TEST_CHECK(memory(800) == "800M" && memory(1000) == "1G" && memory(9 * 1024 + 700) == "10G" && memory(128 * 1024) == "128G");
  TEST_CHECK(rate(0.0) == "0K" && rate(820'000.0) == "820K" && rate(999'600.0) == "1.0M" && rate(9'960'000.0) == "10M");
  TEST_CHECK(rate(48'200'000.0) == "48M" && rate(1'200'000'000.0) == "1.2G");

  // The room for memory follows what the computer has.
  TEST_CHECK(usual(Metric::Memory, reading) == "88G");
  TEST_CHECK(usual(Metric::Memory, {.memoryTotalMb = 126 * 1024}) == "888G");
  TEST_CHECK(usual(Metric::Memory, {.memoryTotalMb = 7 * 1024 + 500}) == "8G");

  // Both ends stay where they are when the numbers grow.
  const auto small = places(std::vector<float>{16.0F, 16.0F, 21.0F}, 12.0F, 117.0F);
  const auto large = places(std::vector<float>{38.0F, 26.0F, 30.0F}, 12.0F, 117.0F);
  TEST_CHECK(small.front() == 12.0F && large.front() == 12.0F);
  TEST_CHECK(small.back() + 21.0F == 117.0F && large.back() + 30.0F == 117.0F);
  TEST_CHECK(small[1] > small[0] + 16.0F && large[1] > large[0] + 38.0F && large[2] > large[1] + 26.0F);
  // On the taskbar two values stand as evenly as three, and wide ones keep the least room at the ends.
  TEST_CHECK(evenPlaces(std::vector<float>{40.0F, 30.0F}, 9.0F, 160.0F) == (std::vector<float>{30.0F, 100.0F}));
  TEST_CHECK(evenPlaces(std::vector<float>{50.0F, 45.0F, 45.0F}, 9.0F, 160.0F).front() == 9.0F);
  TEST_CHECK(places(std::vector<float>{20.0F}, 10.0F, 50.0F) == std::vector<float>{20.0F});
  TEST_CHECK(places({}, 10.0F, 50.0F).empty());

  // Symbols: how full, when it is too hot, and the small sign.
  const Reading warm{.cpu = 12.0, .memoryUsedMb = 24576, .memoryTotalMb = 32768, .cpuTemperature = 94.0};
  TEST_CHECK(std::abs(level(Metric::Cpu, warm).value() - 0.12F) < 0.001F);
  TEST_CHECK(std::abs(level(Metric::Memory, warm).value() - 0.75F) < 0.001F);
  TEST_CHECK(!level(Metric::Network, warm).has_value() && !level(Metric::Gpu, warm).has_value());
  TEST_CHECK(!hot(Metric::CpuTemperature, warm, false) && hot(Metric::CpuTemperature, warm, true));
  TEST_CHECK(hot(Metric::CpuTemperature, {.cpuTemperature = 95.0}, false));
  TEST_CHECK(!hot(Metric::Cpu, {.cpu = 100.0, .cpuTemperature = 99.0}, false));
  TEST_CHECK((split("54°") == std::pair<std::string, std::string>{"54", "°"}));
  TEST_CHECK((split("3.4M") == std::pair<std::string, std::string>{"3.4", "M"}));
  TEST_CHECK((split("–") == std::pair<std::string, std::string>{"–", ""}));

  TEST_CHECK(nameKey(Metric::CpuTemperature) == "stats.names.cpu-temperature");

  // The pill reads every 4 seconds and the card every 2: a point of the line stands for a time, not for a reading.
  using namespace std::chrono_literals;
  const auto now = std::chrono::steady_clock::time_point{} + 1h;
  const std::vector<Sample> readings{{now - 8s, 0.2F}, {now - 4s, 0.4F}, {now - 2s, 0.8F}, {now, 0.6F}};
  const auto line = series(readings, now, 10s, 6); // 10, 8, 6, 4, 2 and 0 seconds ago
  TEST_CHECK(line.size() == 6);
  const std::vector<float> expected{0.2F, 0.2F, 0.3F, 0.4F, 0.8F, 0.6F};
  for (std::size_t i = 0; i < expected.size(); ++i) {
    TEST_CHECK(std::abs(line[i] - expected[i]) < 0.001F);
  }
  TEST_CHECK(series({}, now, 10s, 6).empty());
  return 0;
}
