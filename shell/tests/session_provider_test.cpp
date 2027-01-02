#include "launcher/session_provider.h"
#include "i18n/i18n_service.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string_view>

TEST_MAIN(session_provider) {
  i18n::Service::instance().init("en");
  const SessionProvider provider(nullptr, {.run = [](const SessionAction&) {}, .rebootToFirmware = [] {}});
  const auto found = [&provider](std::string_view query) { return !provider.query(query).empty(); };

  // Letters spread over several words of an action are no match: Enter on "Lock & Sleep" for a file called "Season
  // report" put the computer to sleep.
  TEST_CHECK(!found("season"));
  TEST_CHECK(!found("lease"));

  for (const std::string_view query : {"lock", "lock screen", "lockscreen", "slee", "shut down", "log out", "restart"}) {
    TEST_CHECK(found(query));
  }

  return 0;
}
