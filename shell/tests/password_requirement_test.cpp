#include "shell/lockscreen/password_requirement.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdint>
#include <random>

namespace {

  using Requirement = PasswordRequirement;
  using Reason = Requirement::Reason;

  void ageLimit() {
    Requirement requirement;
    requirement.sessionStarted(1000);
    constexpr std::int64_t kEnd = 1000 + Requirement::kMaxAgeMillis;
    TEST_CHECK(requirement.reason(kEnd - 1) == Reason::None && requirement.remainingMillis(kEnd - 1) == 1);
    TEST_CHECK(requirement.reason(kEnd) == Reason::Age && requirement.remainingMillis(kEnd) == 0);
    requirement.passwordAccepted(kEnd);
    TEST_CHECK(requirement.reason(kEnd) == Reason::None);
    // A password time ahead of the clock is not from this boot.
    TEST_CHECK(requirement.reason(kEnd - 1) == Reason::Age);
  }

  void badTextRequiresThePassword() {
    for (const char* text : {"", "\n", "none", "none ", "none x", "none 5x", "none -5", "phone 5", "None 5", " 5"}) {
      TEST_CHECK(Requirement::parse(text).reason(10) == Reason::Age);
    }
    TEST_CHECK(Requirement::parse("none 5\n").reason(10) == Reason::None);
    TEST_CHECK(Requirement::parse("lockdown 5\n").reason(10) == Reason::LockDown);
  }

  // Only a password clears a requirement, across restarts of the lock process too.
  void runSequence(std::uint32_t seed) {
    std::mt19937 random(seed);
    Requirement requirement;
    std::int64_t now = random() % 100000U;
    requirement.sessionStarted(now);
    std::int64_t passwordAt = now;
    Reason required = Reason::None;
    for (int step = 0; step < 200; ++step) {
      switch (random() % 5U) {
      case 0:
        now += static_cast<std::int64_t>(random() % static_cast<std::uint32_t>(Requirement::kMaxAgeMillis / 2));
        break;
      case 1:
        requirement.require(Reason::Attempts);
        required = std::max(required, Reason::Attempts);
        break;
      case 2:
        requirement.require(Reason::LockDown);
        required = Reason::LockDown;
        break;
      case 3:
        requirement = Requirement::parse(requirement.serialize());
        break;
      case 4:
        requirement.passwordAccepted(now);
        passwordAt = now;
        required = Reason::None;
        break;
      }
      const Reason expected = required != Reason::None                ? required
          : now - passwordAt >= Requirement::kMaxAgeMillis ? Reason::Age
                                                                      : Reason::None;
      TEST_CHECK(requirement.reason(now) == expected);
      TEST_CHECK((requirement.remainingMillis(now) > 0) == (expected == Reason::None));
    }
  }

} // namespace

TEST_MAIN(password_requirement) {
  ageLimit();
  badTextRequiresThePassword();
  for (std::uint32_t seed = 1; seed <= 5000; ++seed) {
    runSequence(seed);
  }
  return 0;
}
