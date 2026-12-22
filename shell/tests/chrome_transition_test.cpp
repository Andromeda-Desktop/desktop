// Bars and docks that a look recreates retire (animate out, then are destroyed) while the new ones arrive. This owner
// decides when a retiring instance dies: on every end reason, at once with motion off, when its output goes away and
// on dispose, and never through a callback that outlives the instance or the owner.

#include "config/config_types.h"
#include "shell/chrome_leaving.h"
#include "shell/chrome_transition.h"
#include "shell/dock/dock_geometry.h"
#include "tests/test_check.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace {

  using shell::ChromeLeaving;
  using shell::ChromeTransition;
  using EndReason = ChromeTransition::EndReason;
  using Id = ChromeTransition::Id;
  using State = ChromeTransition::State;

  constexpr std::uint32_t kOutputA = 1;
  constexpr std::uint32_t kOutputB = 2;

  struct FakeAnimator {
    bool motion = true;
    bool canAnimate = true;
    bool finishAtOnce = false;
    std::map<Id, ChromeTransition::Finish> running;
    std::vector<Id> started;
    std::vector<Id> destroyed;

    ChromeTransition::Hooks hooks() {
      return {
          .motionEnabled = [this] { return motion; },
          .animateOut =
              [this](Id id, ChromeTransition::Finish finish) {
                if (!canAnimate) {
                  return false;
                }
                started.push_back(id);
                if (finishAtOnce) {
                  finish(EndReason::Finished);
                  return true;
                }
                running[id] = std::move(finish);
                return true;
              },
          .destroy = [this](Id id) { destroyed.push_back(id); },
      };
    }

    [[nodiscard]] bool wasDestroyed(Id id) const { return std::ranges::count(destroyed, id) == 1; }
    [[nodiscard]] bool neverDestroyed(Id id) const { return std::ranges::count(destroyed, id) == 0; }
  };

  void endsOnEveryReason() {
    for (const EndReason reason : {EndReason::Finished, EndReason::Retargeted, EndReason::Cancelled}) {
      FakeAnimator fake;
      ChromeTransition transition(fake.hooks());
      const Id id = transition.add(kOutputA);
      TEST_CHECK(transition.state(id) == State::Arriving);
      transition.arrived(id);
      TEST_CHECK(transition.state(id) == State::Resting);

      transition.retire(id);
      TEST_CHECK(transition.state(id) == State::Retiring);
      TEST_CHECK(fake.neverDestroyed(id));
      TEST_CHECK(fake.running.contains(id));

      fake.running[id](reason);
      TEST_CHECK(fake.wasDestroyed(id));
      TEST_CHECK(!transition.contains(id));
      TEST_CHECK(transition.retiringCount() == 0);

      fake.running[id](reason);
      TEST_CHECK(fake.destroyed.size() == 1);
    }
  }

  void secondApplyMidTransitionRetiresArrivingSet() {
    FakeAnimator fake;
    ChromeTransition transition(fake.hooks());
    const Id bar = transition.add(kOutputA);
    const Id dock = transition.add(kOutputA);
    const Id otherOutput = transition.add(kOutputB);
    TEST_CHECK(transition.live(kOutputA).size() == 2);

    transition.retireLive(kOutputA);
    TEST_CHECK(transition.live(kOutputA).empty());
    TEST_CHECK(transition.state(bar) == State::Retiring);
    TEST_CHECK(transition.state(dock) == State::Retiring);
    TEST_CHECK(transition.state(otherOutput) == State::Arriving);

    const Id nextBar = transition.add(kOutputA);
    TEST_CHECK(transition.live(kOutputA) == std::vector<Id>{nextBar});

    transition.retireLive(kOutputA);
    TEST_CHECK(transition.retiringCount() == 3);
    TEST_CHECK(transition.live(kOutputA).empty());
    TEST_CHECK(transition.live(kOutputB) == std::vector<Id>{otherOutput});
  }

  void retiringSetsKeepGoingWhenAnotherIsRetired() {
    FakeAnimator fake;
    ChromeTransition transition(fake.hooks());
    const Id first = transition.add(kOutputA);
    transition.retire(first);
    const Id second = transition.add(kOutputA);
    transition.retire(second);

    TEST_CHECK(transition.retiringCount() == 2);
    TEST_CHECK(fake.neverDestroyed(first));
    fake.running[second](EndReason::Finished);
    TEST_CHECK(fake.wasDestroyed(second));
    TEST_CHECK(fake.neverDestroyed(first));
    TEST_CHECK(transition.state(first) == State::Retiring);
    fake.running[first](EndReason::Finished);
    TEST_CHECK(fake.wasDestroyed(first));
  }

  void outputRemovedWhileRetiring() {
    FakeAnimator fake;
    ChromeTransition transition(fake.hooks());
    const Id leaving = transition.add(kOutputA);
    const Id leavingElsewhere = transition.add(kOutputB);
    const Id arriving = transition.add(kOutputA);
    transition.retire(leaving);
    transition.retire(leavingElsewhere);

    transition.outputGone(kOutputA);
    TEST_CHECK(fake.wasDestroyed(leaving));
    TEST_CHECK(fake.neverDestroyed(leavingElsewhere));
    TEST_CHECK(!transition.contains(arriving));
    TEST_CHECK(fake.neverDestroyed(arriving));

    fake.running[leaving](EndReason::Finished);
    TEST_CHECK(fake.destroyed.size() == 1);
  }

  void goneOutputsDestroyTheirLeavingInstances() {
    struct Instance {
      Id transitionId = 0;
    };
    ChromeLeaving<Instance> leaving;
    FakeAnimator fake;
    ChromeTransition::Hooks hooks = fake.hooks();
    hooks.destroy = [&leaving](Id id) { leaving.destroy(id); };
    ChromeTransition transition(std::move(hooks));
    std::vector<Id> ids;
    for (const std::uint32_t output : {kOutputA, kOutputB, kOutputA}) {
      const Id id = transition.add(output);
      leaving.add(std::make_unique<Instance>(Instance{.transitionId = id}));
      transition.retire(id);
      ids.push_back(id);
    }
    const Id live = transition.add(kOutputA);

    transition.retiringOutputsGone([](std::uint32_t output) { return output == kOutputB; });
    TEST_CHECK(leaving.items().size() == 1);
    TEST_CHECK(leaving.find(ids[1]) != nullptr);
    TEST_CHECK(leaving.find(ids[0]) == nullptr && leaving.find(ids[2]) == nullptr);
    TEST_CHECK(transition.state(live) == State::Arriving);
    TEST_CHECK(transition.retiringCount() == 1);
  }

  void disposeDestroysAllRetiringAndSilencesCallbacks() {
    FakeAnimator fake;
    auto transition = std::make_unique<ChromeTransition>(fake.hooks());
    const Id a = transition->add(kOutputA);
    const Id b = transition->add(kOutputB);
    const Id resting = transition->add(kOutputB);
    transition->retire(a);
    transition->retire(b);

    transition->dispose();
    TEST_CHECK(fake.wasDestroyed(a));
    TEST_CHECK(fake.wasDestroyed(b));
    TEST_CHECK(fake.neverDestroyed(resting));
    TEST_CHECK(transition->retiringCount() == 0);

    fake.running[a](EndReason::Finished);
    fake.running[b](EndReason::Cancelled);
    TEST_CHECK(fake.destroyed.size() == 2);
  }

  void callbackAfterOwnerResetDoesNothing() {
    FakeAnimator fake;
    auto transition = std::make_unique<ChromeTransition>(fake.hooks());
    const Id id = transition->add(kOutputA);
    transition->retire(id);
    ChromeTransition::Finish late = fake.running[id];

    transition.reset();
    TEST_CHECK(fake.wasDestroyed(id));

    late(EndReason::Finished);
    late(EndReason::Cancelled);
    TEST_CHECK(fake.destroyed.size() == 1);
  }

  void staleIdIsIgnored() {
    FakeAnimator fake;
    ChromeTransition transition(fake.hooks());
    const Id stale = transition.add(kOutputA);
    transition.retire(stale);
    ChromeTransition::Finish late = fake.running[stale];
    late(EndReason::Finished);
    const Id next = transition.add(kOutputA);
    transition.retire(next);
    TEST_CHECK(next != stale);

    late(EndReason::Finished);
    TEST_CHECK(transition.state(next) == State::Retiring);
    TEST_CHECK(fake.neverDestroyed(next));
  }

  void motionOffDestroysAtRetireAndArrivesAtRest() {
    FakeAnimator fake;
    fake.motion = false;
    ChromeTransition transition(fake.hooks());
    const Id id = transition.add(kOutputA);
    TEST_CHECK(transition.state(id) == State::Resting);

    transition.retire(id);
    TEST_CHECK(fake.wasDestroyed(id));
    TEST_CHECK(fake.started.empty());
    TEST_CHECK(transition.retiringCount() == 0);
  }

  void cannotAnimateDestroysAtOnce() {
    FakeAnimator fake;
    fake.canAnimate = false;
    ChromeTransition transition(fake.hooks());
    const Id id = transition.add(kOutputA);
    transition.retire(id);
    TEST_CHECK(fake.wasDestroyed(id));
    TEST_CHECK(!transition.contains(id));
  }

  void finishInsideAnimateOutDestroysOnce() {
    FakeAnimator fake;
    fake.finishAtOnce = true;
    ChromeTransition transition(fake.hooks());
    const Id id = transition.add(kOutputA);
    transition.retire(id);
    TEST_CHECK(fake.destroyed == std::vector<Id>{id});
    TEST_CHECK(!transition.contains(id));
  }

  void retireOnlyLeavesNothingArriving() {
    FakeAnimator fake;
    ChromeTransition transition(fake.hooks());
    const Id dock = transition.add(kOutputA);
    transition.arrived(dock);
    transition.retireLive(kOutputA);
    TEST_CHECK(transition.live(kOutputA).empty());
    TEST_CHECK(transition.retiringCount() == 1);
    fake.running[dock](EndReason::Finished);
    TEST_CHECK(fake.wasDestroyed(dock));
    TEST_CHECK(transition.retiringCount() == 0);
  }

  void noRecreateMovesNothing() {
    FakeAnimator fake;
    ChromeTransition transition(fake.hooks());
    const Id id = transition.add(kOutputA);
    transition.arrived(id);
    transition.retireLive(kOutputB);
    TEST_CHECK(fake.started.empty());
    TEST_CHECK(fake.destroyed.empty());
    TEST_CHECK(transition.state(id) == State::Resting);
    TEST_CHECK(transition.retiringCount() == 0);
  }

  void forgetDropsALiveRecordWithoutDestroying() {
    FakeAnimator fake;
    ChromeTransition transition(fake.hooks());
    const Id id = transition.add(kOutputA);
    transition.forget(id);
    TEST_CHECK(!transition.contains(id));
    TEST_CHECK(fake.destroyed.empty());
    transition.retire(id);
    TEST_CHECK(fake.started.empty());
  }

  void edgeOffsetsPointTowardTheEdge() {
    using shell::ChromeEdge;
    using shell::ChromeOffset;
    TEST_CHECK(shell::chromeEdgeOffset(ChromeEdge::Top, 0.0F, 48.0F, 8.0F) == (ChromeOffset{0.0F, -56.0F}));
    TEST_CHECK(shell::chromeEdgeOffset(ChromeEdge::Bottom, 0.0F, 48.0F, 8.0F) == (ChromeOffset{0.0F, 56.0F}));
    TEST_CHECK(shell::chromeEdgeOffset(ChromeEdge::Left, 64.0F, 0.0F, 6.0F) == (ChromeOffset{-70.0F, 0.0F}));
    TEST_CHECK(shell::chromeEdgeOffset(ChromeEdge::Right, 64.0F, 0.0F, 6.0F) == (ChromeOffset{70.0F, 0.0F}));
  }

  void plansFollowTheMotionSpec() {
    using shell::ChromeRole;
    const auto bar = shell::chromeArrivalPlan(ChromeRole::Bar, true, false, 1.0F);
    TEST_CHECK(bar.animate && bar.translate && bar.delayMs == 60.0F);
    const auto dock = shell::chromeArrivalPlan(ChromeRole::Dock, true, false, 1.0F);
    TEST_CHECK(dock.animate && dock.translate && dock.delayMs == 120.0F);
    const auto fast = shell::chromeArrivalPlan(ChromeRole::Dock, true, false, 2.0F);
    TEST_CHECK(fast.delayMs == 60.0F);
    const auto reduced = shell::chromeArrivalPlan(ChromeRole::Dock, true, true, 1.0F);
    TEST_CHECK(reduced.animate && !reduced.translate && reduced.delayMs == 0.0F);
    const auto off = shell::chromeArrivalPlan(ChromeRole::Bar, false, false, 1.0F);
    TEST_CHECK(!off.animate && !off.translate && off.delayMs == 0.0F);

    const auto leave = shell::chromeRetirePlan(true, false);
    TEST_CHECK(leave.animate && leave.translate);
    const auto leaveReduced = shell::chromeRetirePlan(true, true);
    TEST_CHECK(leaveReduced.animate && !leaveReduced.translate);
    TEST_CHECK(!shell::chromeRetirePlan(false, false).animate);
  }

  void dockGateRecreatesOnlyForSurfaceFields() {
    const DockConfig base;
    TEST_CHECK(shell::dock::dockSurfaceFieldsEqual(base, base));

    DockConfig blur = base;
    blur.compositorBlur = !base.compositorBlur;
    TEST_CHECK(shell::dock::dockSurfaceFieldsEqual(base, blur));

    DockConfig border = base;
    border.borderWidth = base.borderWidth + 2.0F;
    TEST_CHECK(shell::dock::dockSurfaceFieldsEqual(base, border));

    DockConfig position = base;
    position.position = DockEdge::Left;
    TEST_CHECK(!shell::dock::dockSurfaceFieldsEqual(base, position));

    DockConfig icon = base;
    icon.iconSize = base.iconSize + 4;
    TEST_CHECK(!shell::dock::dockSurfaceFieldsEqual(base, icon));

    DockConfig pinned = base;
    pinned.pinned.push_back("org.example.App");
    TEST_CHECK(!shell::dock::dockSurfaceFieldsEqual(base, pinned));

    DockConfig opacity = base;
    opacity.backgroundOpacity = base.backgroundOpacity - 0.2F;
    TEST_CHECK(!shell::dock::dockSurfaceFieldsEqual(base, opacity));

    DockConfig mixed = blur;
    mixed.hide = shell::ChromeHiding::Always;
    TEST_CHECK(!shell::dock::dockSurfaceFieldsEqual(base, mixed));
  }

} // namespace

int main() {
  endsOnEveryReason();
  secondApplyMidTransitionRetiresArrivingSet();
  retiringSetsKeepGoingWhenAnotherIsRetired();
  outputRemovedWhileRetiring();
  goneOutputsDestroyTheirLeavingInstances();
  disposeDestroysAllRetiringAndSilencesCallbacks();
  callbackAfterOwnerResetDoesNothing();
  staleIdIsIgnored();
  motionOffDestroysAtRetireAndArrivesAtRest();
  cannotAnimateDestroysAtOnce();
  finishInsideAnimateOutDestroysOnce();
  retireOnlyLeavesNothingArriving();
  noRecreateMovesNothing();
  forgetDropsALiveRecordWithoutDestroying();
  edgeOffsetsPointTowardTheEdge();
  plansFollowTheMotionSpec();
  dockGateRecreatesOnlyForSurfaceFields();
  return 0;
}
