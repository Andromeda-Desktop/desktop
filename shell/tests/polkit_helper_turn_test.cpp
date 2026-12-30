#include "dbus/polkit/polkit_helper_turn.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>

namespace {

  using Clock = PolkitHelperAttempt::Clock;
  using namespace std::chrono_literals;

  void testAnAnswerNeedsAnOpenPrompt() {
    PolkitHelperAttempt attempt;
    const auto now = Clock::time_point{} + 1h;
    TEST_CHECK(!attempt.answer(now, 60s));
    TEST_CHECK(attempt.turn == PolkitHelperTurn::Starting);
    TEST_CHECK(!attempt.answered);

    attempt.prompt();
    TEST_CHECK(attempt.prompting());
    TEST_CHECK(attempt.answer(now, 60s));
    TEST_CHECK(attempt.turn == PolkitHelperTurn::Verifying);
    TEST_CHECK(attempt.answered);
    // A second answer before the next prompt is not sent.
    TEST_CHECK(!attempt.answer(now + 5s, 60s));
    TEST_CHECK(attempt.answerTimeLeft(now) == std::optional<Clock::duration>{60s});
  }

  void testTheDeadlineRunsOnlyWhileVerifying() {
    PolkitHelperAttempt attempt;
    const auto now = Clock::time_point{} + 1h;
    TEST_CHECK(!attempt.answerTimeLeft(now).has_value());
    attempt.prompt();
    TEST_CHECK(!attempt.answerTimeLeft(now).has_value());
    TEST_CHECK(attempt.answer(now, 60s));
    TEST_CHECK(attempt.answerTimeLeft(now + 45s) == std::optional<Clock::duration>{15s});
    TEST_CHECK(attempt.answerTimeLeft(now + 90s) == std::optional<Clock::duration>{Clock::duration::zero()});
    // A follow-up prompt (a second PAM question) stops the clock and keeps the attempt answered.
    attempt.prompt();
    TEST_CHECK(!attempt.answerTimeLeft(now + 90s).has_value());
    TEST_CHECK(attempt.answered);
  }

  // The wrong-password retry starts a new helper. It must not inherit the old answer's deadline: the old one had
  // 15 s left, the new helper gets its own full timeout from its own answer.
  void testARetryStartsWithoutTheOldDeadline() {
    PolkitHelperAttempt attempt;
    const auto now = Clock::time_point{} + 1h;
    attempt.prompt();
    TEST_CHECK(attempt.answer(now, 60s));

    attempt = {};
    TEST_CHECK(attempt.turn == PolkitHelperTurn::Starting);
    TEST_CHECK(!attempt.answered);
    TEST_CHECK(!attempt.answerTimeLeft(now + 45s).has_value());

    attempt.prompt();
    TEST_CHECK(attempt.answer(now + 50s, 60s));
    TEST_CHECK(attempt.answerTimeLeft(now + 60s) == std::optional<Clock::duration>{50s});
  }

} // namespace

TEST_MAIN(polkit_helper_turn) {
  testAnAnswerNeedsAnOpenPrompt();
  testTheDeadlineRunsOnlyWhileVerifying();
  testARetryStartsWithoutTheOldDeadline();
  return 0;
}
