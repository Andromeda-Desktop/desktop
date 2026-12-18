#include "check.h"
#include "server/document_open_roster.h"

#include <array>

using namespace andromeda::document_open;

namespace {
  constexpr Origin here{.workspaceGeneration = 12, .outputGeneration = 20, .activation = {2}};
  constexpr Host remote{
      .rootGeneration = 1, .placementGeneration = 4, .workspaceGeneration = 11, .outputGeneration = 20,
      .eligible = true,
  };
  constexpr Host local{
      .rootGeneration = 2, .placementGeneration = 4, .workspaceGeneration = 12, .outputGeneration = 20,
      .eligible = true,
  };
  constexpr std::array<uint64_t, 1> remoteRequest{remote.rootGeneration};
  constexpr std::array<Host, 1> remoteRoster{remote};
} // namespace

ANDROMEDA_TEST(ordinaryAndRejectedAreDifferent) {
  CHECK(resolve(Grant::Ordinary, {}, {}, {}, {}).choice == Choice::Ordinary);
  CHECK(resolve(Grant::Rejected, here, here, remoteRequest, remoteRoster).choice == Choice::Cancel);
}

ANDROMEDA_TEST(returnsOnlyAnUnambiguousSlotOrAllRemote) {
  const std::array requested{remote.rootGeneration, local.rootGeneration};
  const std::array observed{local, remote};
  const auto result = resolve(Grant::Verified, here, here, requested, observed);
  CHECK(result.choice == Choice::LocalSlot && result.slot == 1);
  CHECK(resolve(Grant::Verified, here, here, remoteRequest, remoteRoster).choice == Choice::FreshHere);

  auto secondLocal = local;
  secondLocal.rootGeneration = remote.rootGeneration;
  const std::array ambiguous{secondLocal, local};
  CHECK(resolve(Grant::Verified, here, here, requested, ambiguous).choice == Choice::Cancel);
}

ANDROMEDA_TEST(rejectsIncompleteAmbiguousAndUnknownRosters) {
  auto uncertain = remote;
  uncertain.eligible = false;
  const std::array unavailable{uncertain};
  CHECK(resolve(Grant::Verified, here, here, remoteRequest, unavailable).choice == Choice::Cancel);
  uncertain.eligible = true;
  uncertain.outputGeneration = 0;
  CHECK(resolve(Grant::Verified, here, here, remoteRequest, std::array{uncertain}).choice == Choice::Cancel);
  CHECK(resolve(Grant::Verified, here, here, remoteRequest, std::array{remote, local}).choice == Choice::Cancel);
  CHECK(resolve(Grant::Verified, here, here, remoteRequest, std::array{local}).choice == Choice::Cancel);
  CHECK(resolve(Grant::Verified, here, here, std::array{remote.rootGeneration, remote.rootGeneration},
                std::array{remote, local}).choice == Choice::Cancel);
  CHECK(resolve(Grant::Verified, here, here, std::array{remote.rootGeneration, local.rootGeneration},
                std::array{remote, remote}).choice == Choice::Cancel);
}

ANDROMEDA_TEST(rejectsReassignedOriginAndSameLocationHostReplacement) {
  auto changed = here;
  changed.activation = {here.activation.id + 1};
  CHECK(resolve(Grant::Verified, here, changed, remoteRequest, remoteRoster).choice == Choice::Cancel);
  changed = here;
  ++changed.outputGeneration;
  CHECK(resolve(Grant::Verified, here, changed, remoteRequest, remoteRoster).choice == Choice::Cancel);
  CHECK(unchanged(std::array{local, remote}, std::array{remote, local}));
  CHECK(!unchanged(remoteRoster, std::array{remote, local}));
  CHECK(!unchanged(std::array{remote, remote}, std::array{remote, local}));
  auto replacement = remote;
  ++replacement.rootGeneration;
  CHECK(!unchanged(remoteRoster, std::array{replacement}));
  replacement = remote;
  ++replacement.placementGeneration;
  CHECK(!unchanged(remoteRoster, std::array{replacement}));
}

int main() { return RUN_TESTS(); }
