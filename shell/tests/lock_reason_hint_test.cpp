// What the line under the lock screen's password field says while an ended timer has the reason card's place.
#include "i18n/i18n.h"
#include "i18n/i18n_service.h"
#include "shell/lockscreen/lock_reason_hint.h"
#include "tests/test_check.h"

int main() {
  i18n::Service::instance().init("en");
  const auto join = [](std::string_view reason, std::string_view text) {
    return i18n::tr("lockscreen.reason-hint", "reason", reason, "text", text);
  };
  const auto line = [&join](std::string_view hint, bool error, bool typing, bool reason = true) {
    return lock_prompt::hintWithReason(
        hint, error, typing, reason ? "Locked from your phone" : "", reason ? "Face unlock is off" : "", join
    );
  };
  // Nothing else to say, also while the password is typed: the whole reason.
  TEST_CHECK(line("", false, false) == "Locked from your phone. Face unlock is off");
  TEST_CHECK(line("", false, true) == "Locked from your phone. Face unlock is off");
  // A finger still opens it.
  TEST_CHECK(line("Touch the reader", false, false) == "Locked from your phone. Touch the reader");
  // What answers the user's typing stays.
  TEST_CHECK(line("Wrong password", true, false) == "Wrong password");
  TEST_CHECK(line("Caps Lock is on", false, true) == "Caps Lock is on");
  // No reason, no change.
  TEST_CHECK(line("", false, false, false).empty());
  TEST_CHECK(line("Look at the camera", false, false, false) == "Look at the camera");
}
