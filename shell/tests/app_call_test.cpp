#include "notification/app_call.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <vector>

namespace {

  Notification notice(const char* category, std::vector<std::string> actions) {
    return {.id = 7, .origin = NotificationOrigin::External, .appName = "WhatsApp", .summary = "Mia", .timeout = 0,
            .urgency = Urgency::Critical, .actions = std::move(actions), .category = category};
  }

} // namespace

TEST_MAIN(app_call) {
  const std::vector<std::string> incoming{"default", "Open", "call-android.declineIntent", "Decline",
                                          "call-android.answerIntent", "Answer"};
  const auto rings = appCall(notice("call.incoming", incoming));
  TEST_CHECK((rings == AppCall{7, "Mia", "WhatsApp", true, "call-android.answerIntent", "call-android.declineIntent", true, ""}));
  const auto runs = appCall(notice("call.ongoing", {"call-android.hangUpIntent", "Hang up"}));
  TEST_CHECK((runs == AppCall{7, "Mia", "WhatsApp", false, "", "call-android.hangUpIntent", false, ""}));
  TEST_CHECK(appCall(notice("call.ongoing", {})).has_value());
  TEST_CHECK(!appCall(notice("call.incoming", {"action-0", "Answer"})));
  TEST_CHECK(!appCall(notice("call.unanswered", incoming)) && !appCall(notice("im.received", incoming)));
  auto own = notice("call.incoming", incoming);
  own.origin = NotificationOrigin::Internal;
  TEST_CHECK(!appCall(own));
  TEST_CHECK(sameCall("WhatsApp", "Mia", "whatsapp", "Mia") && sameCall("WhatsApp", "", "WhatsApp", "Mia"));
  TEST_CHECK(!sameCall("WhatsApp", "Mia", "WhatsApp", "Leo") && !sameCall("Signal", "Mia", "WhatsApp", "Mia"));
  TEST_CHECK(!sameCall("", "Mia", "", "Mia")); // a phone number's call has no app
  return 0;
}
