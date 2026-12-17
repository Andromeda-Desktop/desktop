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
  PermissionChangeFeedback scope;
  scope.setRecursive(true);
  scope.begin(1);
  expect(scope.applying() && !scope.retry(), "the edit is pending; no retry yet");
  scope.setRecursive(false);
  expect(scope.recursive(), "the scope stays fixed during a running edit");
  expect(scope.finish(0, "denied", true, false), "the denial settles the only group");
  expect(scope.retry() == 0, "an explicit retry is now available");
  scope.setRecursive(false);
  expect(!scope.retry() && !scope.beginRetry(0), "a stale recursive retry cannot start");
  expect(scope.retryInvalidated() && scope.groups()[0].error == "denied", "scope change keeps the result and explains the retry removal");
  scope.setRecursive(true);
  expect(!scope.retry(), "switching the checkbox back never revives an old retry");
  scope.begin(1);
  expect(!scope.retryInvalidated(), "a fresh edit clears the old scope warning");
  scope.finish(0, "new denial", true, false);
  expect(scope.retry() == 0, "a new edit can independently offer authorization");

  // Stand-in for several permission jobs and one-shot helper replies. No chmod,
  // password, subprocess or actual filesystem is involved.
  PermissionChangeFeedback batch;
  batch.begin(4);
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
  return g_failures == 0 ? 0 : 1;
}
