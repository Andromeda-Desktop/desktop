#include "shell/control_center/detail/wifi_other_form.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>

namespace {

  using control_center::hiddenJoinEnabled;
  using Security = INetworkService::HiddenSecurity;

} // namespace

TEST_MAIN(wifi_other_form) {
  TEST_CHECK(!hiddenJoinEnabled("", Security::Open, ""));
  TEST_CHECK(!hiddenJoinEnabled("", Security::Password, "longenough"));
  TEST_CHECK(hiddenJoinEnabled("Lab-Private", Security::Open, ""));
  TEST_CHECK(hiddenJoinEnabled("Lab-Private", Security::Open, "ignored"));

  TEST_CHECK(!hiddenJoinEnabled("Lab-Private", Security::Password, ""));
  TEST_CHECK(!hiddenJoinEnabled("Lab-Private", Security::Password, "1234567"));
  TEST_CHECK(hiddenJoinEnabled("Lab-Private", Security::Password, "12345678"));

  // The length is in bytes: two 3-byte characters and two ASCII ones are eight bytes.
  TEST_CHECK(hiddenJoinEnabled("Lab-Private", Security::Password, "\xe2\x82\xac\xe2\x82\xac" "ab"));

  TEST_CHECK(hiddenJoinEnabled("Lab-Private", Security::Password, std::string(63, 'k')));
  TEST_CHECK(!hiddenJoinEnabled("Lab-Private", Security::Password, std::string(64, 'k')));
  TEST_CHECK(hiddenJoinEnabled(std::string(32, 's'), Security::Open, ""));
  TEST_CHECK(!hiddenJoinEnabled(std::string(33, 's'), Security::Open, ""));
  return 0;
}
