// Pauses in a recording: seeded random pauses and buffers of picture and sound, also late ones. The kept sound has no
// gap and no overlap, a picture lies where the sound captured at the same time lies, and the length is what was kept.
#include "capture/recording_timeline.h"

#include <algorithm>
#include <format>
#include <print>
#include <random>
#include <string>
#include <vector>

using recording::Timeline;
using Time = Timeline::Time;
using namespace std::chrono_literals;

namespace {

  int g_failures = 0;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      if (g_failures <= 20) {
        std::println(stderr, "FAIL {}", what);
      }
    }
  }

  void testByHand() {
    Timeline line(100s);
    check(!line.place(99s).has_value(), "before the begin");
    check(line.place(100s) == Time(0s), "the begin is second 0");
    line.pause(110s);
    check(line.paused() && !line.place(110s).has_value() && !line.place(115s).has_value(), "nothing while paused");
    check(line.place(109s) == Time(9s), "a late picture from before the pause");
    check(line.length(150s) == Time(10s), "the length stands still");
    line.pause(112s);
    check(line.length(150s) == Time(10s), "a second pause changes nothing");
    line.resume(120s);
    line.resume(130s);
    check(line.place(120s) == Time(10s) && line.place(125s) == Time(15s), "it goes on where it paused");
    check(line.length(125s) == Time(15s), "the length goes on");
    const auto parts = line.cut(109s, 121s);
    check(
        parts
            == std::vector<Timeline::Part>{{.from = 109s, .to = 110s, .at = 9s}, {.from = 120s, .to = 121s, .at = 10s}},
        "sound across a pause is cut in two that touch"
    );
    line.pause(119s);
    check(line.length(200s) == Time(10s), "a pause cannot reach back over the one before");
    line.resume(0s);
    check(line.place(125s) == Time(15s), "a resume before its pause is a pause of nothing");
  }

  void testRandom() {
    for (unsigned seed = 0; seed < 400; ++seed) {
      std::mt19937 random(seed);
      const auto upTo = [&](std::int64_t most) { return Time(static_cast<std::int64_t>(random()) % (most + 1)); };
      const Time begin = 1s + upTo(50'000'000);
      Timeline line(begin);

      Time now = begin;
      Time heard = begin;
      std::vector<Timeline::Part> kept;
      std::vector<std::pair<Time, Time>> pictures;
      for (int step = 0; step < 300; ++step) {
        now += upTo(30'000'000);
        if (random() % 9U == 0U) {
          line.paused() ? line.resume(now) : line.pause(now);
        }
        // Sound comes in whole buffers, up to two behind.
        while (heard + 2 * 21'333'333ns < now || random() % 4U == 0U) {
          const Time next = heard + 21'333'333ns;
          if (next > now) {
            break;
          }
          for (const auto& part : line.cut(heard, next)) {
            kept.push_back(part);
          }
          heard = next;
        }
        if (const auto at = line.place(now); at.has_value()) {
          pictures.emplace_back(now, *at);
        }
      }
      Time end{};
      for (const auto& part : kept) {
        check(part.at == end, std::format("seed {}: sound at {} follows {}", seed, part.at.count(), end.count()));
        check(part.from < part.to, "a part has a length");
        end = part.at + (part.to - part.from);
      }
      check(end == line.length(heard), std::format("seed {}: the length is what was kept", seed));
      Time before{-1};
      for (const auto& [captured, at] : pictures) {
        check(at > before, "pictures go forward");
        before = at;
        for (const auto& part : kept) {
          if (captured >= part.from && captured < part.to) {
            check(at == part.at + (captured - part.from), std::format("seed {}: picture and sound together", seed));
          }
        }
      }
    }
  }

} // namespace

int main() {
  testByHand();
  testRandom();
  if (g_failures == 0) {
    std::println("recording timeline: all passed");
  }
  return g_failures == 0 ? 0 : 1;
}
