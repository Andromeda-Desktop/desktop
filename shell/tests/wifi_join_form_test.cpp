#include "shell/settings/wifi_join_form.h"
#include "tests/test_check.h"

#include <string>

namespace {

  using settings::WifiJoinForm;

  void testTypingNeedsAnOpenForm() {
    WifiJoinForm form;
    form.setPassword("hunter2");
    form.setIdentity("me");
    form.fail("nope");
    TEST_CHECK(!form.isOpen());
    TEST_CHECK(form.password().empty() && form.identity().empty() && form.error().empty());
  }

  void testClosingForgetsEverything() {
    WifiJoinForm form;
    form.open("Cafe");
    form.setPassword("hunter2");
    form.setIdentity("me");
    form.fail("identity required");
    TEST_CHECK(form.isOpen() && form.ssid() == "Cafe" && form.password() == "hunter2");
    form.close();
    TEST_CHECK(!form.isOpen());
    TEST_CHECK(form.ssid().empty() && form.password().empty() && form.identity().empty() && form.error().empty());
  }

  // Opening another network, or Join (which opens the empty SSID), starts from nothing.
  void testOpeningAnotherNetworkStartsClean() {
    WifiJoinForm form;
    form.open("Cafe");
    form.setPassword("hunter2");
    form.fail("password required");
    form.open("Library");
    TEST_CHECK(form.ssid() == "Library" && form.password().empty() && form.error().empty());
    form.setPassword("x");
    form.open({});
    TEST_CHECK(!form.isOpen() && form.password().empty());
  }

} // namespace

int main() {
  testTypingNeedsAnOpenForm();
  testClosingForgetsEverything();
  testOpeningAnotherNetworkStartsClean();
  return 0;
}
