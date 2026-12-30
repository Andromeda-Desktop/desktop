// The live places of a bar: a running thing keeps its place until it ends, and the place under the pointer never changes.

#include "shell/live_activity/live_places.h"

#include "tests/test_check.h"
#include "tests/test_main.h"

#include <optional>
#include <string>
#include <vector>

namespace {

  std::vector<std::string> keys(const LivePlaces& places) {
    std::vector<std::string> out;
    for (const auto& place : places.places()) {
      out.push_back(place.key);
    }
    return out;
  }
  using Keys = std::vector<std::string>;
  constexpr auto kNoPointer = std::nullopt;

} // namespace

TEST_MAIN(live_places) {
  const std::vector<bool> rests{true, true, false}; // weather, next event, nothing

  {
    // The empty place first, then the resting ones from the last.
    LivePlaces places;
    TEST_CHECK(places.sync(Keys{"copy"}, rests, kNoPointer));
    TEST_CHECK(keys(places) == Keys({"", "", "copy"}));
    TEST_CHECK(!places.sync(Keys{"copy"}, rests, kNoPointer));
    // A more important one does not push the first aside.
    (void)places.sync(Keys{"call", "copy"}, rests, kNoPointer);
    TEST_CHECK(keys(places) == Keys({"", "call", "copy"}));
    (void)places.sync(Keys{"call", "recording", "copy", "phone"}, rests, kNoPointer);
    TEST_CHECK(keys(places) == Keys({"recording", "call", "copy"}));
    TEST_CHECK(places.waiting() == Keys{"phone"} && places.countPlace() == 2U);
    // The place that comes free goes to the one that waits; the others stay.
    (void)places.sync(Keys{"recording", "copy", "phone"}, rests, kNoPointer);
    TEST_CHECK(keys(places) == Keys({"recording", "phone", "copy"}));
    TEST_CHECK(places.waiting().empty() && !places.countPlace().has_value());
  }
  {
    // Under the pointer an ended thing stays, marked, and nothing takes its place.
    LivePlaces places;
    (void)places.sync(Keys{"a", "b", "c", "d"}, rests, kNoPointer);
    TEST_CHECK(keys(places) == Keys({"c", "b", "a"}));
    (void)places.sync(Keys{"b", "c", "d"}, rests, 2U);
    TEST_CHECK(keys(places) == Keys({"c", "b", "a"}) && places.places()[2].ended);
    TEST_CHECK(places.waiting() == Keys{"d"});
    (void)places.sync(Keys{"b", "c", "d"}, rests, kNoPointer);
    TEST_CHECK(keys(places) == Keys({"c", "b", "d"}) && !places.places()[2].ended);
  }
  {
    // A resting face under the pointer keeps its place too.
    LivePlaces places;
    (void)places.sync(Keys{"a"}, {true, true}, 1U);
    TEST_CHECK(keys(places) == Keys({"a", ""}));
  }
  {
    // A call never waits behind a job; the least important one that shows makes room, unless the pointer is on it.
    LivePlaces places;
    (void)places.sync(Keys{"a", "b"}, {true, true}, kNoPointer);
    TEST_CHECK(keys(places) == Keys({"b", "a"}));
    (void)places.sync(Keys{"call", "a", "b"}, {true, true}, kNoPointer, 1);
    TEST_CHECK(keys(places) == Keys({"call", "a"}) && places.waiting() == Keys{"b"});
    LivePlaces one;
    (void)one.sync(Keys{"a"}, {true}, kNoPointer);
    (void)one.sync(Keys{"call", "a"}, {true}, 0U, 1);
    TEST_CHECK(keys(one) == Keys{"a"} && one.waiting() == Keys{"call"});
    (void)one.sync(Keys{"call", "a"}, {true}, kNoPointer, 1);
    TEST_CHECK(keys(one) == Keys{"call"} && one.waiting() == Keys{"a"});
  }
  {
    // A narrower bar: the ones past its end move in or wait.
    LivePlaces places;
    (void)places.sync(Keys{"a", "b"}, rests, kNoPointer);
    TEST_CHECK(keys(places) == Keys({"", "b", "a"}));
    (void)places.sync(Keys{"a", "b"}, {true, true}, kNoPointer);
    TEST_CHECK(keys(places) == Keys({"a", "b"}));
    (void)places.sync(Keys{"a", "b"}, {}, kNoPointer);
    TEST_CHECK(places.places().empty() && places.waiting() == Keys({"a", "b"}));
    TEST_CHECK(!places.countPlace().has_value());
  }
  return 0;
}
