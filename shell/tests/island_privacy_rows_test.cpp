#include "shell/island/island_privacy_rows.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>
#include <vector>

namespace {

  using namespace island_privacy;

  void testLinkSplitsPerPhoneAndStops() {
    const std::vector<Capture> captures{
        {.kind = Microphone, .appName = "Firefox", .processId = 10},
        {.kind = Screen, .appName = std::string(kLinkSession), .processId = 20},
        {.kind = Microphone, .appName = std::string(kLinkSession), .processId = 20},
    };
    const auto out = rows(captures, {{.deviceId = "a1", .name = "OnePlus 12"}}, 99, false);
    TEST_CHECK(out.size() == 2U);
    TEST_CHECK(out[0].owner == Owner::LinkPhone);
    TEST_CHECK(out[0].title == "OnePlus 12");
    TEST_CHECK(out[0].deviceId == "a1");
    TEST_CHECK(out[0].kinds == (Screen | Microphone));
    TEST_CHECK(out[0].stoppable());
    TEST_CHECK(out[1].title == "Firefox");
    TEST_CHECK(!out[1].stoppable());
  }

  void testLinkWithoutViewerCannotStop() {
    const auto out = rows({{.kind = Screen, .appName = std::string(kLinkSession)}}, {}, 99, false);
    TEST_CHECK(out.size() == 1U);
    TEST_CHECK(out[0].title == "Link");
    TEST_CHECK(!out[0].stoppable());
  }

  void testOwnCaptureIsTheRecorderOnlyWhileRecording() {
    const std::vector<Capture> captures{{.kind = Screen, .appName = "andromeda-shell", .processId = 42}};
    TEST_CHECK(rows(captures, {}, 42, true).at(0).owner == Owner::Recorder);
    TEST_CHECK(rows(captures, {}, 42, false).at(0).owner == Owner::App);
  }

  void testOverflowFoldsIntoTheLastRow() {
    std::vector<Capture> captures;
    for (const char* app : {"a", "b", "c", "d", "e"}) {
      captures.push_back({.kind = Microphone, .appName = app});
    }
    captures.push_back({.kind = Camera, .appName = "cam"});
    const auto out = rows(captures, {}, 0, false);
    TEST_CHECK(out.size() == kMaxRows);
    TEST_CHECK(out[0].title == "cam");
    TEST_CHECK(out[2].owner == Owner::More);
    TEST_CHECK(out[2].more == 4U);
    TEST_CHECK(out[2].kinds == Microphone);
  }

} // namespace

TEST_MAIN(island_privacy_rows) {
  testLinkSplitsPerPhoneAndStops();
  testLinkWithoutViewerCannotStop();
  testOwnCaptureIsTheRecorderOnlyWhileRecording();
  testOverflowFoldsIntoTheLastRow();
  return 0;
}
