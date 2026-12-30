#include "shell/session/session_end_blockers.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>
#include <vector>

TEST_MAIN(session_end_blockers) {
  using session_end::blockingApps;
  using session_end::LogoutHold;
  using session_end::OpenWindow;

  // Many windows of one app are one row; a stuck app leads, then the ones with a reason, each group by name.
  const std::vector<OpenWindow> windows{
      {.id = "1", .appId = "writer", .name = "Writer"},
      {.id = "2", .appId = "mail", .name = "Mail"},
      {.id = "3", .appId = "writer", .name = "Writer"},
      {.id = "4", .appId = "code", .name = "Code", .notResponding = true},
      {.id = "5", .appId = "code", .name = "Code"},
      {.id = "6", .name = "no app"},
      {.id = "7", .name = "no app"},
      {.id = "8", .appId = "mpv", .name = "mpv"},
  };
  const std::vector<LogoutHold> holds{{.appId = "mail", .name = "Mail", .reason = "Sending"},
                                      {.appId = "backup", .name = "Backup", .reason = "Copying"}};
  const auto apps = blockingApps(windows, holds);
  TEST_CHECK(apps.size() == 7);
  TEST_CHECK(apps[0].appId == "code" && apps[0].windows.size() == 2);
  TEST_CHECK(apps[0].stuck == std::vector<std::size_t>{3});
  TEST_CHECK(apps[1].appId == "backup" && apps[1].windows.empty());
  TEST_CHECK(apps[2].appId == "mail" && apps[2].reason == "Sending" && apps[2].windows.size() == 1);
  TEST_CHECK(apps[3].appId == "mpv");
  TEST_CHECK(apps[4].appId.empty() && apps[5].appId.empty() && apps[4].key != apps[5].key);
  TEST_CHECK(apps[6].appId == "writer" && apps[6].windows == (std::vector<std::size_t>{0, 2}));

  TEST_CHECK(blockingApps({}, {}).empty());
  return 0;
}
