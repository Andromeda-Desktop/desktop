#include "calculator/calculation_worker.h"
#include "tests/test_check.h"
#include "tests/test_deferred.h"

#include <optional>

// The time limit is for a calculation, not for loading the engine: what is asked while it loads still gets its answer.
int main(int argc, char** argv) {
  using namespace desk_calc;
  TEST_CHECK(argc == 2);
  Worker worker({argv[1]});
  std::optional<Result> launcher;
  std::optional<Result> app;
  worker.submit(Consumer::Launcher, {.expression = "first"}, [](Result) {});
  worker.submit(Consumer::Launcher, {.expression = "second"}, [&](Result r) { launcher = std::move(r); });
  worker.submit(Consumer::App, {.expression = "app", .commit = true}, [&](Result r) { app = std::move(r); });
  TEST_CHECK(runDeferredUntil([&] { return launcher && app; }, std::chrono::seconds(20)));
  TEST_CHECK(launcher->status == Status::Success && launcher->value == "second");
  TEST_CHECK(app->status == Status::Success && app->value == "app");

  // Changed definitions load the engine again.
  worker.resetDefinitions();
  std::optional<Result> again;
  worker.submit(Consumer::Launcher, {.expression = "again"}, [&](Result r) { again = std::move(r); });
  TEST_CHECK(runDeferredUntil([&] { return again.has_value(); }, std::chrono::seconds(20)));
  TEST_CHECK(again->status == Status::Success && again->value == "again");
  return 0;
}
