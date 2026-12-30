#include "notification/one_alert.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

TEST_MAIN(one_alert) {
  using Side = OneAlert::Side;
  TEST_CHECK(OneAlert::side("droiduin-org.example.chat") == Side::Here);
  TEST_CHECK(OneAlert::side("droiduin-org.example.chat.desktop") == Side::Here);
  TEST_CHECK(OneAlert::side("org.andromeda.Link") == Side::Phone);
  TEST_CHECK(OneAlert::side("firefox") == Side::None);
  TEST_CHECK(OneAlert::side("") == Side::None);

  OneAlert alerts;
  // The first of the two alerts, from either side; the other is quiet, once.
  TEST_CHECK(!alerts.told(Side::Here, "Chat", "Maya", 1000));
  TEST_CHECK(alerts.told(Side::Phone, "Chat", "Maya", 1003));
  TEST_CHECK(!alerts.told(Side::Phone, "Chat", "Maya", 1010));
  TEST_CHECK(alerts.told(Side::Here, "Chat", "Maya", 1012));
  // Another person, another app, the same side twice, and one much later are news.
  TEST_CHECK(!alerts.told(Side::Here, "Chat", "Leo", 2000));
  TEST_CHECK(!alerts.told(Side::Phone, "Chat", "Priya", 2001));
  TEST_CHECK(!alerts.told(Side::Phone, "Mail", "Leo", 2002));
  TEST_CHECK(!alerts.told(Side::Here, "Chat", "Leo", 2003));
  TEST_CHECK(!alerts.told(Side::Phone, "Chat", "Leo", 2003 + OneAlert::kTogether + 1));
  // Any other app is never touched, nor one without a title.
  TEST_CHECK(!alerts.told(Side::None, "Chat", "Maya", 3000));
  TEST_CHECK(!alerts.told(Side::Here, "Chat", "", 3000));
  TEST_CHECK(!alerts.told(Side::Phone, "Chat", "", 3001));

  alerts.setOn(false);
  TEST_CHECK(!alerts.told(Side::Here, "Chat", "Maya", 4000));
  TEST_CHECK(!alerts.told(Side::Phone, "Chat", "Maya", 4001));
  return 0;
}
