#include "check.h"
#include "surface/first_map_launch_receipt.h"

#include <chrono>

using namespace andromeda;
using namespace std::chrono_literals;

namespace {
  struct Display : Trackable {};
  struct Space : Trackable {
    bool selected = true;
    RequestEpoch activation;
    bool active() const { return selected; }
    LatestRequest::Ticket activationTicket() const { return activation.ticket(); }
    bool activationCurrent(LatestRequest::Ticket ticket) const { return activation.current(ticket); }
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

  constexpr LatestRequest::Ticket sessionTicket{7};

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
      return {&source, &workspace, &output, workspace.activationTicket(), sessionTicket, minted + 2s};
    }
    Receipt::Map landed() {
      return {
        .firstMap = true, .usedOrdinaryLaunchOrigin = true, .visibleAndFocused = true, .sessionUnlocked = true,
        .sessionTicket = sessionTicket, .workspace = &workspace, .output = &output,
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
  f.workspace.activation.advance();
  CHECK(!Receipt(f.origin()).consume(f.landed(), f.minted));
  f.workspace.selected = true;
  f.workspace.activation.advance();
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
  later.sessionTicket = {sessionTicket.id + 2};
  CHECK(!Receipt(f.origin()).consume(later, f.minted));

  FirstMapPlacementReply afterMap;
  CHECK(afterMap.arm());
  afterMap.publish(true, f.origin().sessionTicket);
  CHECK(afterMap.take(later.sessionTicket) == false);
  CHECK(!afterMap.take(f.origin().sessionTicket));
}

ANDROMEDA_TEST(cancellationIsTerminalAndMailboxCannotFollowAnotherRoot) {
  FirstMapPlacementReply reply;
  CHECK(!reply.take(sessionTicket));
  CHECK(!reply.awaitingResult());
  CHECK(reply.arm());
  CHECK(reply.awaitingResult());
  CHECK(!reply.arm());
  reply.publish(false, sessionTicket);
  CHECK(!reply.awaitingResult());
  reply.publish(true, sessionTicket);
  CHECK(reply.take(sessionTicket) == false);
  CHECK(!reply.take(sessionTicket));
  CHECK(!reply.arm());
}

ANDROMEDA_TEST(delayedReplyRechecksPlacement) {
  bool samePlacement = true;
  FirstMapPlacementReply receipt;
  CHECK(receipt.arm());
  receipt.publish(true, sessionTicket, [&samePlacement] { return samePlacement; });
  samePlacement = false;
  CHECK(receipt.take(sessionTicket) == false);
  samePlacement = true;
  CHECK(!receipt.take(sessionTicket));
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
