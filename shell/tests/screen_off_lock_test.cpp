#include "idle/screen_off_lock.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdint>
#include <random>

// Random screen, unlock and time events; the caller's timer is a deadline that starts and stops with waiting().
namespace {

  void runSequence(std::uint32_t seed) {
    constexpr std::int64_t kDelay = ScreenOffLock::kDelay.count();
    std::mt19937 random(seed);
    ScreenOffLock lock;
    bool screenOn = true;
    std::int64_t now = 0;
    std::int64_t deadline = -1;
    // The user-visible promise: a desktop dark and unlocked since then locks kDelay later.
    std::int64_t openSince = -1;
    bool locked = false;

    const auto sync = [&] {
      if (!lock.waiting()) {
        deadline = -1;
      } else if (deadline < 0) {
        deadline = now + kDelay;
      }
    };
    for (int step = 0; step < 400; ++step) {
      switch (random() % 4U) {
      case 0: // power events repeat, for example when a second screen changes
        screenOn = random() % 2U == 0U;
        lock.setScreenOn(screenOn);
        if (screenOn) {
          openSince = -1;
        } else if (openSince < 0 && !locked) {
          openSince = now;
        }
        break;
      case 1:
        if (locked) {
          locked = false;
          lock.onUnlocked();
          openSince = screenOn ? -1 : now;
        }
        break;
      default:
        ++now;
        if (deadline >= 0 && now >= deadline) {
          TEST_CHECK(!screenOn);
          lock.onDelayElapsed();
          TEST_CHECK(!lock.waiting());
          locked = true;
          openSince = -1;
        }
        break;
      }
      sync();
      TEST_CHECK(!(screenOn && lock.waiting()));
      TEST_CHECK(openSince < 0 || now - openSince < kDelay);
    }
  }

  void wakeCancels() {
    ScreenOffLock lock;
    lock.setScreenOn(false);
    TEST_CHECK(lock.waiting());
    lock.setScreenOn(true);
    TEST_CHECK(!lock.waiting());
    lock.onDelayElapsed();
    lock.setScreenOn(false);
    TEST_CHECK(lock.waiting());
  }

  // Another power event of the same dark period does not lock again after the lock was asked for.
  void locksOncePerDarkPeriod() {
    ScreenOffLock lock;
    lock.setScreenOn(false);
    lock.onDelayElapsed();
    lock.setScreenOn(false);
    TEST_CHECK(!lock.waiting());
    lock.onUnlocked();
    TEST_CHECK(lock.waiting());
  }

} // namespace

TEST_MAIN(screen_off_lock) {
  wakeCancels();
  locksOncePerDarkPeriod();
  for (std::uint32_t seed = 1; seed <= 5000; ++seed) {
    runSequence(seed);
  }
  return 0;
}
