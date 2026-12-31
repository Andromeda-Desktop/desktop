#include "notification/notification_manager.h"
#include "tests/test_main.h"

#include <algorithm>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

  bool check(bool condition, const char* message) {
    if (!condition) {
      std::cerr << "FAIL: " << message << '\n';
    }
    return condition;
  }

} // namespace

TEST_MAIN(notification_popup) {
  bool ok = true;

  ok &= check(normalizeNotifyExpireTimeout(-1, Urgency::Critical) == 0, "a critical notification with the default timeout never expires");
  ok &= check(normalizeNotifyExpireTimeout(-1, Urgency::Normal) == 5000, "a normal notification with the default timeout lasts 5 s");
  ok &= check(normalizeNotifyExpireTimeout(-1, Urgency::Low) == 5000, "a low notification with the default timeout lasts 5 s");
  ok &= check(normalizeNotifyExpireTimeout(8000, Urgency::Critical) == 8000, "an explicit timeout is kept for a critical notification");
  ok &= check(normalizeNotifyExpireTimeout(0, Urgency::Normal) == 0, "an explicit 0 never expires");

  NotificationManager manager;
  std::vector<std::pair<uint32_t, CloseReason>> closed;
  manager.setCloseCallback([&closed](uint32_t id, CloseReason reason, const std::string&) { closed.emplace_back(id, reason); });

  const auto add = [&manager](std::string summary, int32_t timeout) {
    return manager.addOrReplace(NotificationRequest{.appName = "popup-test", .summary = std::move(summary), .timeout = timeout});
  };

  const uint32_t timed = add("timed", 5000);
  ok &= check(manager.nextExpiryTimeoutMs() >= 0, "an unclaimed notification expires on the manager's clock");

  manager.claimPopup(timed);
  ok &= check(manager.nextExpiryTimeoutMs() == -1, "a claimed notification has no manager expiry while its popup waits or shows");
  manager.processExpired();
  ok &= check(manager.all().size() == 1, "a claimed notification stays active");

  manager.popupEnded(timed);
  ok &= check(manager.all().empty(), "the popup ending closes a timed notification");
  ok &= check(
      closed.size() == 1 && closed[0].first == timed && closed[0].second == CloseReason::Expired,
      "a timed notification whose popup ended is reported closed as expired"
  );

  const uint32_t persistent = add("persistent", 0);
  manager.claimPopup(persistent);
  manager.popupEnded(persistent);
  ok &= check(manager.all().size() == 1 && manager.all().front().id == persistent, "a persistent notification stays active after its popup");
  ok &= check(closed.size() == 1, "a persistent notification is not reported closed when its popup ends");

  manager.popupEnded(timed);
  ok &= check(closed.size() == 1, "a popup ending for a closed notification reports nothing");

  const uint32_t replaced = add("progress 1", 5000);
  manager.claimPopup(replaced);
  (void)manager.addOrReplace(
      NotificationRequest{.replacesId = replaced, .appName = "popup-test", .summary = "progress 2", .timeout = 5000}
  );
  ok &= check(manager.nextExpiryTimeoutMs() == -1, "a replace keeps a claimed notification's manager clock off");

  manager.releasePopup(replaced);
  const int left = manager.nextExpiryTimeoutMs();
  ok &= check(left > 4000 && left <= 5000, "a released notification gets its full timeout from the release");
  ok &= check(closed.size() == 1, "a release does not close the notification");
  manager.popupEnded(replaced);
  ok &= check(closed.size() == 1, "a popup ending after its release does not close the notification");

  NotificationManager flood;
  std::vector<std::pair<uint32_t, CloseReason>> expired;
  flood.setCloseCallback([&expired](uint32_t id, CloseReason reason, const std::string&) {
    expired.emplace_back(id, reason);
  });
  const auto post = [&flood](const char* app, std::string summary, Urgency urgency) {
    return flood.addOrReplace(
        NotificationRequest{.appName = app, .summary = std::move(summary), .urgency = urgency, .timeout = 0}
    );
  };
  const uint32_t alarm = flood.addInternal(ShellNotice{
      .appName = "chat",
      .summary = "alarm",
      .target = NoticeTarget::Nothing{},
      .buttons = {{"stop", "Stop", NoticeTarget(NoticeTarget::Nothing{})}},
      .timeout = 0,
  });
  const uint32_t critical = post("chat", "critical", Urgency::Critical);
  const uint32_t first = post("chat", "message 0", Urgency::Normal);
  for (std::size_t i = 1; i + 2 < kMaxLiveNotificationsPerApp; ++i) {
    (void)post("chat", "message " + std::to_string(i), Urgency::Normal);
  }
  ok &= check(expired.empty(), "an app at the limit loses nothing");

  (void)post("chat", "one too many", Urgency::Normal);
  ok &= check(
      expired == std::vector<std::pair<uint32_t, CloseReason>>{{first, CloseReason::Expired}},
      "past the limit the app's oldest ordinary notification expires"
  );
  ok &= check(flood.all().size() == kMaxLiveNotificationsPerApp, "an app holds no more than the limit");
  const NotificationHistoryEntry* gone = flood.findHistoryEntry(first);
  ok &= check(
      gone != nullptr && !gone->active && gone->closeReason == CloseReason::Expired, "the expired one is in the history"
  );

  expired.clear();
  const uint32_t oldestCritical = post("mail", "urgent 0", Urgency::Critical);
  for (std::size_t i = 1; i <= kMaxLiveNotificationsPerApp; ++i) {
    (void)post("mail", "urgent " + std::to_string(i), Urgency::Critical);
  }
  ok &= check(
      expired == std::vector<std::pair<uint32_t, CloseReason>>{{oldestCritical, CloseReason::Expired}},
      "when all of an app's are critical, its oldest goes"
  );
  const auto live = [&flood](uint32_t id) {
    return std::ranges::any_of(flood.all(), [id](const Notification& n) { return n.id == id; });
  };
  ok &= check(live(alarm) && live(critical), "the shell's alarm and another app's notifications stay");

  if (!ok) {
    return 1;
  }
  std::cout << "PASS\n";
  return 0;
}
