#include "protocols/app_opened_log.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdlib>

TEST_MAIN(app_opened_log) {
  setenv("TZ", "NPT-5:45", 1); // Kathmandu, without a need for the time zone files
  tzset();
  TEST_CHECK(AppOpenedLog::dayOf(0) == 0);
  TEST_CHECK(AppOpenedLog::dayOf(18 * 3600 + 15 * 60) == 1); // midnight there, 18:15 in UTC
  TEST_CHECK(AppOpenedLog::dayOf(1798081200) - AppOpenedLog::dayOf(1798081200 - 86400) == 1);
  TEST_CHECK(AppOpenedLog::dayOf(951782400) == 11016); // 29 February 2000

  AppOpenedLog log;
  TEST_CHECK(!log.since().has_value() && !log.last("org.kde.krita").has_value());
  TEST_CHECK(log.note("org.kde.krita", 100));
  TEST_CHECK(!log.note("org.kde.krita", 100)); // once a day
  TEST_CHECK(log.note("org.gimp.GIMP", 101) && log.note("org.kde.krita", 105));
  TEST_CHECK(!log.note("org.kde.krita", 90)); // a clock set back

  AppOpenedLog read;
  read.parse(log.serialize() + "nonsense\n\n17\n");
  TEST_CHECK(read.since() == 100 && read.last("org.kde.krita") == 105 && read.last("org.gimp.GIMP") == 101);
  TEST_CHECK(read.serialize() == log.serialize());

  // Days older than the record keeps go, and the record then starts no earlier than the oldest day it can know.
  TEST_CHECK(log.note("org.kde.okular", 102 + AppOpenedLog::kKeepDays));
  TEST_CHECK(!log.last("org.gimp.GIMP").has_value() && log.last("org.kde.krita") == 105);
  TEST_CHECK(log.since() == 102);
  return 0;
}
