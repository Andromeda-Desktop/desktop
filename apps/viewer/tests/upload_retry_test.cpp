#include "upload_retry.h"

#include <cstdio>
#include <cstdlib>

namespace {
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      std::exit(1);
    }
  }
} // namespace

int main() {
  using viewer::UploadRetry;
  using std::chrono::milliseconds;
  UploadRetry retry;
  UploadRetry::Time now{};
  check(retry.due(1, now), "a picture that never failed is due");
  check(!retry.wait(now), "nothing to wait for");

  // One that never works is tried a known number of times, however often it is asked for.
  int tries = 0;
  for (int ms = 0; ms < 60000; ++ms) {
    now += milliseconds{1};
    if (retry.due(1, now)) {
      ++tries;
      retry.failed(1, now);
    }
  }
  check(tries == static_cast<int>(UploadRetry::kWaits.size()) + 1, "it stops after the last time");
  check(retry.gaveUp(1) && !retry.wait(now), "no timer runs for it any more");
  check(retry.due(2, now), "another one is not held up by it");

  // Another picture for it starts again.
  retry.clear(1);
  check(retry.due(1, now) && !retry.gaveUp(1), "a new picture is tried at once");
  check(retry.failed(1, now) && !retry.due(1, now), "it waits after it failed");
  check(retry.wait(now) == UploadRetry::kWaits[0], "for the first wait");
  (void)retry.failed(3, now - milliseconds{20});
  check(retry.wait(now) == UploadRetry::kWaits[0] - milliseconds{20}, "the one that is due first counts");
  check(retry.due(1, now + UploadRetry::kWaits[0]), "then it is due");
  // One whose page went away keeps no timer running.
  retry.forgetDue(now + milliseconds{40});
  check(retry.wait(now) == UploadRetry::kWaits[0], "the one that was due is gone, the other waits");
  return 0;
}
