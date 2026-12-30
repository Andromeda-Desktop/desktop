#include "view/launch_origin.h"

#include "check.h"

#include <wayland-server-core.h>

using andromeda::LaunchOrigin;
using andromeda::Workspace;
using andromeda::WorkspaceLaunchAnchor;

namespace {
  int g_place;
  Workspace* const kPlace = reinterpret_cast<Workspace*>(&g_place);

  std::shared_ptr<WorkspaceLaunchAnchor> anchorOn(Workspace* workspace) {
    return std::make_shared<WorkspaceLaunchAnchor>(WorkspaceLaunchAnchor{workspace});
  }

  LaunchOrigin::Start start(std::shared_ptr<WorkspaceLaunchAnchor> anchor, uint32_t timeoutMsec = 0) {
    return {
        .token = "t", .anchor = std::move(anchor), .workspaceId = "1", .scratchpad = "", .timeoutMsec = timeoutMsec
    };
  }

  int onTimeout(void* data) {
    ++*static_cast<int*>(data);
    return 0;
  }
} // namespace

ANDROMEDA_TEST(aLaunchHoldsItsPlaceUntilCleared) {
  LaunchOrigin launch;
  CHECK(launch.begin(start(anchorOn(kPlace)), nullptr, onTimeout, nullptr));
  CHECK(launch.pending());
  CHECK(!launch.begin(start(anchorOn(kPlace)), nullptr, onTimeout, nullptr));
  CHECK(!launch.awaitsOnlyMapOn(kPlace));
  launch.dropToken();
  CHECK(launch.awaitsOnlyMapOn(kPlace));
  CHECK(launch.clear() == kPlace);
  CHECK(!launch.pending() && launch.workspaceId().empty());
}

ANDROMEDA_TEST(aHeldTokenBlocksTheNextLaunchAfterTheClear) {
  LaunchOrigin launch;
  CHECK(launch.begin(start(anchorOn(kPlace)), nullptr, onTimeout, nullptr));
  (void)launch.clear();
  CHECK(launch.holdsToken("t"));
  CHECK(!launch.begin(start(anchorOn(kPlace)), nullptr, onTimeout, nullptr));
}

ANDROMEDA_TEST(aLostWorkspaceLeavesTheLaunchPendingWithoutAPlace) {
  LaunchOrigin launch;
  const auto anchor = anchorOn(kPlace);
  CHECK(launch.begin(start(anchor), nullptr, onTimeout, nullptr));
  anchor->workspace = nullptr;
  CHECK(launch.workspaceLost());
  CHECK(launch.clear() == nullptr);
  CHECK(!launch.workspaceLost());
}

ANDROMEDA_TEST(aClearedLaunchNeverTimesOut) {
  wl_event_loop* loop = wl_event_loop_create();
  int fired = 0;
  {
    LaunchOrigin launch;
    CHECK(launch.begin(start(anchorOn(kPlace), 1), loop, onTimeout, &fired));
    (void)launch.clear();
    wl_event_loop_dispatch(loop, 20);
    CHECK(fired == 0);
    launch.dropToken();
    CHECK(launch.begin(start(anchorOn(kPlace), 1), loop, onTimeout, &fired));
  }
  wl_event_loop_dispatch(loop, 20);
  CHECK(fired == 0);
  wl_event_loop_destroy(loop);
}

int main() { return RUN_TESTS(); }
