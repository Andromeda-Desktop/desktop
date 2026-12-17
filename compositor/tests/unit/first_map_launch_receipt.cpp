#include "check.h"
#include "view/first_map_launch_receipt.h"

#include <chrono>

using namespace andromeda;
using namespace std::chrono_literals;

namespace {
  struct Display : Trackable {};
  struct Space : Trackable {
    bool selected = true;
    uint64_t generation = 2;
    bool active() const { return selected; }
    uint64_t activationGeneration() const { return generation; }
  };
  struct FileWindow : Trackable {
    bool onScreen = true;
    Space* space = nullptr;
    Display* display = nullptr;
    bool mapped() const { return onScreen; }
    Space* workspace() const { return space; }
    Display* currentOutput() const { return display; }
  };
  using Receipt = FirstMapLaunchReceipt<FileWindow, Space, Display>;

  struct Fixture {
    Display output;
    Space workspace;
    FileWindow source;
    Receipt::Clock::time_point minted{};
    Fixture() {
      source.space = &workspace;
      source.display = &output;
    }

    Receipt::Origin origin() {
      return {&source, &workspace, &output, workspace.activationGeneration(), 7, minted + 2s};
    }
    Receipt::Map landed() {
      return {
        .firstMap = true, .usedOrdinaryLaunchOrigin = true, .visibleAndFocused = true, .sessionUnlocked = true,
        .sessionGeneration = 7, .workspace = &workspace, .output = &output,
      };
    }
  };
} // namespace

ANDROMEDA_TEST(resolvesOnlyOnceOnMatchingFirstMap) {
  Fixture f;
  Receipt receipt(f.origin());
  CHECK(receipt.consume(f.landed(), f.minted + 1s));
  CHECK(!receipt.consume(f.landed(), f.minted + 1s));
  Receipt original(f.origin());
  Receipt moved(std::move(original));
  CHECK(!original.consume(f.landed(), f.minted));
  CHECK(moved.consume(f.landed(), f.minted));
}

ANDROMEDA_TEST(rejectsRemapRuleOverrideHiddenFocusAndLock) {
  Fixture f;
  bool Receipt::Map::* cases[] = {
      &Receipt::Map::firstMap, &Receipt::Map::usedOrdinaryLaunchOrigin,
      &Receipt::Map::visibleAndFocused, &Receipt::Map::sessionUnlocked,
  };
  for (auto field : cases) {
    Receipt receipt(f.origin());
    auto invalid = f.landed();
    invalid.*field = false;
    CHECK(!receipt.consume(invalid, f.minted));
    CHECK(!receipt.consume(f.landed(), f.minted));
  }
}

ANDROMEDA_TEST(expiryAndWorkspaceChangesFailClosed) {
  Fixture f;
  CHECK(!Receipt(f.origin()).consume(f.landed(), f.minted + 2s));
  Space otherWorkspace;
  Display otherOutput;
  auto mapped = f.landed();
  mapped.workspace = &otherWorkspace;
  CHECK(!Receipt(f.origin()).consume(mapped, f.minted));
  mapped = f.landed();
  mapped.output = &otherOutput;
  CHECK(!Receipt(f.origin()).consume(mapped, f.minted));

  Receipt interrupted(f.origin());
  f.workspace.selected = false;
  ++f.workspace.generation;
  CHECK(!Receipt(f.origin()).consume(f.landed(), f.minted));
  f.workspace.selected = true;
  ++f.workspace.generation;
  CHECK(!interrupted.consume(f.landed(), f.minted));
}

ANDROMEDA_TEST(sourceAndDestinationLifetimesStayBound) {
  Fixture f;
  Receipt moved(f.origin());
  Space otherWorkspace;
  f.source.space = &otherWorkspace;
  CHECK(!moved.consume(f.landed(), f.minted));

  f.source.space = &f.workspace;
  Receipt closed(f.origin());
  f.source.onScreen = false;
  CHECK(!closed.consume(f.landed(), f.minted));
  f.source.onScreen = true;
  Receipt remapped(f.origin());
  f.source.invalidateRefs();
  CHECK(!remapped.consume(f.landed(), f.minted));

  Receipt lostDisplay(f.origin());
  f.output.invalidateRefs();
  CHECK(!lostDisplay.consume(f.landed(), f.minted));
  Receipt lostWorkspace(f.origin());
  f.workspace.invalidateRefs();
  CHECK(!lostWorkspace.consume(f.landed(), f.minted));
}

ANDROMEDA_TEST(unlockDoesNotRevivePriorMapProof) {
  Fixture f;
  auto later = f.landed();
  later.sessionGeneration += 2;
  CHECK(!Receipt(f.origin()).consume(later, f.minted));

  FirstMapPlacementReply afterMap;
  CHECK(afterMap.arm());
  afterMap.publish(true, f.origin().sessionGeneration);
  CHECK(afterMap.take(later.sessionGeneration) == false);
  CHECK(!afterMap.take(f.origin().sessionGeneration));
}

ANDROMEDA_TEST(cancellationIsTerminalAndMailboxCannotFollowAnotherRoot) {
  FirstMapPlacementReply reply;
  CHECK(!reply.take(7));
  CHECK(!reply.awaitingResult());
  CHECK(reply.arm());
  CHECK(reply.awaitingResult());
  CHECK(!reply.arm());
  reply.publish(false, 7);
  CHECK(!reply.awaitingResult());
  reply.publish(true, 7);
  CHECK(reply.take(7) == false);
  CHECK(!reply.take(7));
  CHECK(!reply.arm());
}

ANDROMEDA_TEST(delayedReplyRechecksPlacement) {
  bool samePlacement = true;
  FirstMapPlacementReply receipt;
  CHECK(receipt.arm());
  receipt.publish(true, 7, [&samePlacement] { return samePlacement; });
  samePlacement = false;
  CHECK(receipt.take(7) == false);
  samePlacement = true;
  CHECK(!receipt.take(7));
}

ANDROMEDA_TEST(guardedRootLeavesBothRestoreRecordsForOrdinaryRecovery) {
  bool crashRecord = true;
  bool xdgRecord = true;
  int crashLookups = 0;
  int xdgLookups = 0;
  const auto configureOrMap = [&](bool guarded, OpeningRestorePhase phase) {
    if (const auto consume = openingRestoreConsumption(guarded, phase)) {
      ++crashLookups;
      ++xdgLookups;
      if (*consume) {
        crashRecord = false;
        xdgRecord = false;
      }
    }
  };

  // Ordinary configure may inspect both records; the fresh, rejected document
  // root cannot inspect or consume them at map or on a later remap.
  configureOrMap(false, OpeningRestorePhase::Configure);
  configureOrMap(true, OpeningRestorePhase::Configure);
  configureOrMap(true, OpeningRestorePhase::Map);
  configureOrMap(true, OpeningRestorePhase::Map);
  CHECK(crashRecord && xdgRecord);
  CHECK(crashLookups == 1 && xdgLookups == 1);

  configureOrMap(false, OpeningRestorePhase::Map);
  CHECK(!crashRecord && !xdgRecord);
  CHECK(crashLookups == 2 && xdgLookups == 2);
}

int main() { return RUN_TESTS(); }
