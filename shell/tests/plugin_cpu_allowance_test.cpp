// Plays scripts against the allowance on a clock of its own: each updates as soon as the interval it is given is over.

#include "scripting/plugin_cpu_allowance.h"
#include "tests/test_main.h"

#include <chrono>
#include <print>

namespace {
  using namespace std::chrono_literals;
  using std::chrono::milliseconds;
  using std::chrono::nanoseconds;

  int gFailures = 0;

  void expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "plugin_cpu_allowance_test: {}", message);
      ++gFailures;
    }
  }

  struct Script {
    PluginCpuAllowance allowance;
    PluginCpuAllowance::Clock::time_point now{1h};
    int notices = 0;

    // The share of a core it used, in percent.
    double play(nanoseconds cost, milliseconds wanted, nanoseconds length) {
      nanoseconds used{0};
      const auto start = now;
      while (now - start < length) {
        allowance.charge(cost, true, now);
        used += cost;
        notices += allowance.takeNotice(now) ? 1 : 0;
        now += allowance.interval(wanted);
      }
      return 100.0 * static_cast<double>(used.count()) / static_cast<double>(nanoseconds(now - start).count());
    }
  };
} // namespace

TEST_MAIN(plugin_cpu_allowance) {
  {
    Script cheap;
    (void)cheap.play(300us, 50ms, 1h);
    expect(cheap.allowance.interval(50ms) == 50ms, "a script under the share keeps its interval");
    expect(cheap.notices == 0, "a script under the share is not reported");
  }
  {
    Script heavy;
    (void)heavy.play(15ms, 16ms, 2min);
    expect(heavy.notices == 1, "a script that stays over the share is reported once");
    expect(heavy.play(15ms, 16ms, 1h) < 1.1, "a script over the share is held to it");
    expect(heavy.notices == 1, "and not reported again");

    (void)heavy.play(50us, 100ms, 5min);
    expect(heavy.allowance.interval(100ms) == 100ms, "a script that got cheap has its interval back");
  }
  {
    Script burst;
    (void)burst.play(20ms, 100ms, 4s);
    expect(burst.allowance.interval(100ms) > 100ms, "a spent allowance stretches the interval");
    (void)burst.play(100us, 1s, 2min);
    expect(burst.allowance.interval(1s) == 1s, "a burst is over once the allowance refilled");
    expect(burst.notices == 0, "a burst is not reported");
  }
  {
    Script stream;
    for (int i = 0; i < 3000; ++i) {
      stream.allowance.charge(5ms, false, stream.now);
      stream.now += 20ms;
    }
    expect(stream.allowance.spent(stream.now), "what a stream costs is counted");
    expect(
        stream.allowance.interval(1s) == PluginCpuAllowance::kMaxInterval, "its updates wait as long as an update may"
    );
  }
  return gFailures == 0 ? 0 : 1;
}
