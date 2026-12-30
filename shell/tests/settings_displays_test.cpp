#include "shell/settings/display_undo.h"
#include "shell/settings/settings_content_displays.h"
#include "tests/test_main.h"

#include <cstdint>
#include <print>
#include <vector>

namespace {

  int g_failures = 0;

  void expectTrue(const char* what, bool cond) {
    if (!cond) {
      std::println(stderr, "settings_displays_test: FAIL: {}", what);
      ++g_failures;
    }
  }

  void expectPair(const char* what, std::pair<int, int> actual, std::pair<int, int> expected) {
    if (actual != expected) {
      std::println(stderr, "settings_displays_test: FAIL: {} = ({}, {}), expected ({}, {})", what, actual.first,
                   actual.second, expected.first, expected.second);
      ++g_failures;
    }
  }

  void expectStr(const char* what, std::string_view actual, std::string_view expected) {
    if (actual != expected) {
      std::println(stderr, "settings_displays_test: FAIL: {} = '{}', expected '{}'", what, actual, expected);
      ++g_failures;
    }
  }

  zwlr_output_mode_v1* fakeMode(std::uintptr_t id) { return reinterpret_cast<zwlr_output_mode_v1*>(id); }

} // namespace

TEST_MAIN(settings_displays) {
  using namespace settings;

  // shortDisplayName trims verbose corporate suffixes and keeps concise names readable.
  expectStr("HKC overseas", shortDisplayName("HKC OVERSEAS LIMITED", "G2722P", "DP-2"), "HKC G2722P");
  expectStr("Dell Inc", shortDisplayName("Dell Inc.", "U2723QE", "DP-1"), "Dell U2723QE");
  expectStr("Brand already in model", shortDisplayName("LG Display", "LG UltraFine", "DP-1"), "LG UltraFine");
  expectStr("Empty make", shortDisplayName("", "G2722P", "DP-2"), "G2722P");
  expectStr("Fallback connector", shortDisplayName("", "", "DP-2"), "DP-2");

  // A computer that turns while a display is changed: the turn is its own, and neither Apply nor Revert saves it.
  const OutputHeadConfig upright{.name = "eDP-1", .transform = 0, .scale = 1.0};
  const OutputHeadConfig turned{.name = "eDP-1", .transform = 1, .scale = 1.0};
  const OutputHeadConfig larger{.name = "eDP-1", .transform = 1, .scale = 2.0};
  const OutputHeadConfig byHand{.name = "eDP-1", .transform = 2, .scale = 1.0};
  expectTrue("an untouched display follows", editAfterChange(turned, turned, upright) == upright);
  expectTrue(
      "a picked size turns with the computer",
      editAfterChange(larger, turned, upright) == OutputHeadConfig{.name = "eDP-1", .transform = 0, .scale = 2.0}
  );
  expectTrue("a turn picked by hand stays", editAfterChange(byHand, turned, upright) == byHand);

  // effectiveDisplayLogicalSize falls back when mode is nullptr or scale <= 0 (e.g. freshly enabled display).
  OutputHead monitor{
      .name = "DP-2",
      .modes =
          {
              OutputMode{.handle = fakeMode(1), .width = 2560, .height = 1440, .refreshMhz = 60000, .preferred = true},
              OutputMode{.handle = fakeMode(2), .width = 2560, .height = 1440, .refreshMhz = 200000, .preferred = false},
          },
      .currentMode = nullptr,
      .enabled = true,
      .scale = 1.0,
  };
  OutputHeadConfig noMode{.name = "DP-2", .enabled = true, .mode = nullptr, .x = 0, .y = 0, .scale = 0.0};
  expectPair("displayLogicalSize null mode", displayLogicalSize(monitor, noMode), {0, 0});
  expectPair("effectiveDisplayLogicalSize falls back to preferred/highest Hz", effectiveDisplayLogicalSize(monitor, noMode),
             {2560, 1440});

  OutputHeadConfig rotated{.name = "DP-2", .enabled = true, .mode = fakeMode(2), .x = 0, .y = 0, .transform = 1, .scale = 2.0};
  expectPair("effectiveDisplayLogicalSize scaled & rotated", effectiveDisplayLogicalSize(monitor, rotated), {720, 1280});

  // displayPlacementPosition places laptop cleanly on all four sides of monitor.
  const OutputHeadConfig anchor{.name = "DP-2", .x = 0, .y = 0};
  expectPair("RightOf", displayPlacementPosition(anchor, {2560, 1440}, {1920, 1080}, DisplayPlacement::RightOf), {2560, 0});
  expectPair("LeftOf", displayPlacementPosition(anchor, {2560, 1440}, {1920, 1080}, DisplayPlacement::LeftOf), {-1920, 0});
  expectPair("Above", displayPlacementPosition(anchor, {2560, 1440}, {1920, 1080}, DisplayPlacement::Above), {0, -1080});
  expectPair("Below", displayPlacementPosition(anchor, {2560, 1440}, {1920, 1080}, DisplayPlacement::Below), {0, 1440});

  // snapDisplayPosition resolves overlaps onto the nearest valid edge instead of failing.
  const std::vector<DisplayLayoutRect> twoDisplays = {
      {.index = 0, .x = 0, .y = 0, .w = 1920, .h = 1080, .active = true},     // laptop on left
      {.index = 1, .x = 1920, .y = 0, .w = 2560, .h = 1440, .active = true},  // monitor on right
  };
  // Drag laptop across midpoint of monitor -> snaps cleanly to right of monitor (4480, 0).
  expectPair("Drag across to right edge", snapDisplayPosition(twoDisplays, twoDisplays[0], 3400, 30, 120), {4480, 0});
  // Drag laptop slightly overlapping monitor from the left -> snaps back flush to left edge (0, 0).
  expectPair("Drag partial overlap stays left", snapDisplayPosition(twoDisplays, twoDisplays[0], 300, 20, 120), {0, 0});
  // Drag laptop above monitor -> snaps cleanly to top edge (1920, -1080).
  expectPair("Drag above monitor", snapDisplayPosition(twoDisplays, twoDisplays[0], 1950, -900, 120), {1920, -1080});
  // Drag laptop below monitor -> snaps cleanly to bottom edge (1920, 1440).
  expectPair("Drag below monitor", snapDisplayPosition(twoDisplays, twoDisplays[0], 1950, 1300, 120), {1920, 1440});
  // Drag laptop under monitor, right edges nearly level -> right edges align (2560, 1440).
  expectPair(
      "Drag below, right-aligned", snapDisplayPosition(twoDisplays, twoDisplays[0], 2550, 1450, 120), {2560, 1440}
  );
  // Drag laptop left of monitor, bottom edges nearly level -> bottom edges align (0, 360).
  expectPair("Drag left, bottom-aligned", snapDisplayPosition(twoDisplays, twoDisplays[0], 10, 350, 120), {0, 360});

  // A level drag across the monitor stays beside it: left while the laptop's centre is left of the monitor's centre,
  // right after.
  for (int dx = 200; dx <= 4400; dx += 100) {
    const auto [nx, ny] = snapDisplayPosition(twoDisplays, twoDisplays[0], dx, 0, 120);
    const bool pastCentre = dx + 960 > 1920 + 1280;
    expectTrue("Level drag stays in the monitor's row", ny >= 0 && ny + 1080 <= 1440);
    expectTrue("Level drag lands on the side its centre is on", nx == (pastCentre ? 4480 : 0));
  }
  expectPair("Level drag past the centre", snapDisplayPosition(twoDisplays, twoDisplays[0], 2400, 0, 120), {4480, 0});

  // Never overlaps active neighbours for any tested drag offset.
  for (int dx = -3000; dx <= 5000; dx += 500) {
    for (int dy = -2000; dy <= 2000; dy += 500) {
      const auto [nx, ny] = snapDisplayPosition(twoDisplays, twoDisplays[0], dx, dy, 120);
      const DisplayLayoutRect& o = twoDisplays[1];
      const bool overlaps = nx < o.x + o.w && o.x < nx + twoDisplays[0].w && ny < o.y + o.h && o.y < ny + twoDisplays[0].h;
      expectTrue("Resolved position never overlaps neighbour", !overlaps);
    }
  }

  // A revert takes back what was tried and nothing the computer did since: a panel that turned with it stays turned.
  {
    const std::vector<OutputHeadConfig> before{
        {.name = "eDP-1", .mode = fakeMode(1), .scale = 1.0},
        {.name = "DP-1", .mode = fakeMode(2), .x = 1920, .scale = 1.0},
    };
    std::vector<OutputHeadConfig> tried = before;
    tried[0].scale = 2.0;
    tried[1].x = 960;
    expectTrue("Revert with no turn", revertedDisplays(before, tried, tried) == before);

    std::vector<OutputHeadConfig> now = tried;
    now[0].transform = 1;
    now[1].x = 540; // the turn moved the display beside it
    std::vector<OutputHeadConfig> expected = before;
    expected[0].transform = 1;
    expected[1].x = 1500;
    expectTrue("Revert keeps a turn", revertedDisplays(before, tried, now) == expected);

    std::vector<OutputHeadConfig> triedTurn = before;
    triedTurn[0].transform = 2;
    expectTrue("Revert takes back a tried turn", revertedDisplays(before, triedTurn, triedTurn) == before);
  }

  // Displays go back later too: after a restart of the shell, or once a monitor is connected again.
  {
    OutputHead laptop{.id = 1, .name = "eDP-1", .make = "Laptop", .enabled = false};
    OutputHead monitor{
        .id = 2,
        .name = "DP-1",
        .make = "Maker\xff",
        .model = "One",
        .modes = {OutputMode{.handle = fakeMode(1), .width = 2560, .height = 1440, .refreshMhz = 60000}},
        .currentMode = fakeMode(1),
        .enabled = true,
        .x = 10,
        .scale = 1.25,
    };
    const std::vector<DisplayBefore> before{displayBefore(laptop), displayBefore(monitor)};
    expectTrue("The list survives its text", readDisplayUndo(displayUndoText(before)).size() == 2);
    expectTrue("Text of an empty list", displayUndoText({}).empty() && readDisplayUndo("").empty());
    expectTrue("Text that is no list", readDisplayUndo("{\"a\": 1}").empty() && readDisplayUndo("[{}, 3]").empty());

    // The monitor reconnected: a new head, with a mode of its own.
    laptop.enabled = true;
    monitor.id = 7;
    monitor.modes.front().width = 800;
    const auto read = readDisplayUndo(displayUndoText(before));
    auto due = connectedDisplays(read, std::vector{laptop, monitor});
    expectTrue("Both displays go back", due.size() == 2 && !due[0].enabled && due[1].enabled);
    expectTrue(
        "A reconnected monitor gets its old mode",
        due.size() == 2
            && due[1].savedMode == OutputModeValues{.headId = 7, .width = 2560, .height = 1440, .refreshMhz = 60000}
            && due[1].x == 10
            && due[1].scale == 1.25
    );
    expectTrue("The last lit display stays on", connectedDisplays(read, std::vector{laptop}).empty());

    OutputHead other = monitor;
    other.model = "Two";
    due = connectedDisplays(read, std::vector{laptop, other});
    expectTrue("Another monitor on the connector is left alone", due.size() == 1 && due[0].name == "eDP-1");

    std::vector<DisplayBefore> newer{read[0]};
    newer[0].config.scale = 3.0;
    const auto joined = joinedDisplays(newer, read);
    expectTrue(
        "A newer entry wins", joined.size() == 2 && joined[0].config.scale == 3.0 && joined[1].config.name == "DP-1"
    );

    // Mirroring and HDR go back on the same list, also after an earlier change of the same display.
    std::vector<DisplayBefore> mirrored{before[1]};
    mirrored[0].mirrorOf = "";
    mirrored[0].hdr = "off";
    const auto both = readDisplayUndo(displayUndoText(joinedDisplays({before[1]}, mirrored)));
    expectTrue(
        "The way back from mirroring and HDR survives its text",
        both.size() == 1 && both[0].mirrorOf == "" && both[0].hdr == "off"
    );
    expectTrue(
        "Only a connected display's entry is put back",
        connectedEntries(both, std::vector{laptop}).empty() && connectedEntries(both, std::vector{monitor}).size() == 1
    );
  }

  if (g_failures != 0) {
    std::println(stderr, "settings_displays_test: {} failure(s)", g_failures);
    return 1;
  }
  return 0;
}
