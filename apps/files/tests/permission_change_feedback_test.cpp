#include "permission_change_feedback.h"

#include <cstdio>

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* message) {
    if (!ok) {
      std::fprintf(stderr, "permission_change_feedback_test: %s\n", message);
      ++g_failures;
    }
  }
} // namespace

int main() {
  // Simulated Get Info checkbox and job callbacks: changing the selected scope removes
  // the old authorization offer, even if the user switches back again.
  constexpr PermissionControl kControl = PermissionControl::OwnerAccess;
  PermissionChangeFeedback running;
  running.setRecursive(true);
  running.begin(kControl, 1);
  running.setRecursive(false);
  expect(!running.recursive(), "the checkbox follows the press during a running edit");
  expect(running.finish(0, "denied", true, false), "the denial settles the only group");
  expect(!running.retry() && running.retryInvalidated(), "a denial of the old scope is not offered again");

  PermissionChangeFeedback scope;
  scope.setRecursive(true);
  scope.begin(kControl, 1);
  expect(scope.applying() && !scope.retry(), "the edit is pending; no retry yet");
  expect(scope.finish(0, "denied", true, false), "the denial settles the only group");
  expect(scope.retry() == 0, "an explicit retry is now available");
  scope.setRecursive(false);
  expect(!scope.retry() && !scope.beginRetry(0), "a stale recursive retry cannot start");
  expect(scope.retryInvalidated() && scope.groups()[0].error == "denied", "scope change keeps the result and explains the retry removal");
  scope.setRecursive(true);
  expect(!scope.retry(), "switching the checkbox back never revives an old retry");
  scope.begin(kControl, 1);
  expect(!scope.retryInvalidated(), "a fresh edit clears the old scope warning");
  scope.finish(0, "new denial", true, false);
  expect(scope.retry() == 0, "a new edit can independently offer authorization");

  // Stand-in for several permission jobs and one-shot helper replies. No chmod,
  // password, subprocess or actual filesystem is involved.
  PermissionChangeFeedback batch;
  batch.begin(kControl, 4);
  expect(!batch.finish(2, "gone", false, false), "out-of-order groups still wait for the batch");
  expect(!batch.finish(3, "another denial", true, false), "no retry before all original jobs settle");
  expect(!batch.finish(0, "partial denial", true, true), "partial denial records an actual change");
  expect(batch.finish(1, "", false, true), "the final result settles the edit");
  expect(batch.changed() && batch.retry() == 0, "known changes and both denied groups are retained");
  expect(batch.beginRetry(0) && batch.authorizing() && !batch.beginRetry(3), "one explicit prompt at a time");
  batch.finishRetry(false, "approval cancelled");
  expect(batch.changed() && batch.retry() == 0 && batch.groups()[0].error == "partial denial" &&
             batch.retryMessage() == "approval cancelled",
         "cancelling approval does not erase the prior partial result");
  expect(batch.beginRetry(0), "a cancelled retry may be requested again explicitly");
  batch.finishRetry(true, "");
  expect(batch.groups()[0].error.empty() && batch.groups()[2].error == "gone" &&
             batch.groups()[3].error == "another denial" && batch.retry() == 3,
         "success resolves only the selected group");
  expect(batch.beginRetry(3), "remaining denied group can be retried");
  batch.finishRetry(true, "");
  expect(!batch.retry() && batch.groups()[2].error == "gone", "an unrelated failure survives all retries");

  // Choices made while an edit runs: one waits per control, the newest wins, none is lost.
  PermissionChangeFeedback queue;
  queue.begin(PermissionControl::OwnerAccess, 1);
  queue.wait({.control = PermissionControl::OwnerAccess, .value = 1});
  queue.wait({.control = PermissionControl::Owner, .value = 1000});
  queue.wait({.control = PermissionControl::OwnerAccess, .value = 2});
  expect(queue.waiting().size() == 2 && !queue.next(), "nothing starts while an edit runs");
  expect(queue.finish(0, "denied", true, false), "the running edit ends");
  const auto first = queue.next();
  expect(first && first->control == PermissionControl::Owner && first->value == 1000, "the other control goes first");
  expect(queue.follow(first->control, 1) == std::vector<std::size_t>{0}, "another control's failure stays");
  expect(queue.pending(1) && !queue.pending(0) && queue.groups()[0].error == "denied", "only the new change runs");
  expect(queue.finish(1, "", false, true) && queue.retry() == 0, "the kept denial is still offered");
  const auto second = queue.next();
  expect(second && second->value == 2, "the newest choice of the control is applied");
  expect(queue.follow(second->control, 1).empty(), "a newer choice replaces its control's old failure");
  expect(!queue.next() && queue.waiting().empty(), "nothing is left over");
  return g_failures == 0 ? 0 : 1;
}
