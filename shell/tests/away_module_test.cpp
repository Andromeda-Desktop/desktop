// Another person's timer that rings here is one ring and one notification however often their session asks, and the
// computer that woke for it is told once.
#include "app/modules/away_module.h"
#include "notification/notification_manager.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

TEST_MAIN(away_module) {
  NotificationManager notifications;
  bool somebodyElse = false;
  int sounds = 0;
  int wakes = 0;
  AwayModule away(
      notifications,
      {
          .somebodyElse = [&somebodyElse] { return somebodyElse; },
          .ringSound = [&sounds] { ++sounds; },
          .wokeForRing = [&wakes] { ++wakes; },
          .ringingStopped = [] {},
      }
  );

  // The one at the screen is not this user: nothing rings in the background.
  somebodyElse = true;
  away.onOthersRing(1001, "Sam", false);
  TEST_CHECK(!away.othersRinging() && sounds == 0 && notifications.all().empty());
  somebodyElse = false;

  away.resumed();
  away.onOthersRing(1001, "Sam", false);
  away.onOthersRing(1001, "Sam", false);
  TEST_CHECK(away.othersRinging() && wakes == 1 && sounds == 1 && notifications.all().size() == 1);

  away.onOthersRing(1002, "Kim", true);
  TEST_CHECK(wakes == 1 && sounds == 2 && notifications.all().size() == 2);

  away.stop();
  TEST_CHECK(!away.othersRinging());
  return 0;
}
