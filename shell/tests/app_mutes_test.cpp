#include "notification/app_mutes.h"
#include "notification/notification_manager.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <ctime>
#include <string>

TEST_MAIN(app_mutes) {
  // One app under either name it sends.
  TEST_CHECK(AppMutes::identity("org.telegram.desktop", "Telegram") == "org.telegram");
  TEST_CHECK(AppMutes::identity("Slack.desktop", "slack") == "slack");
  TEST_CHECK(AppMutes::identity("", "My App") == "my app");

  AppMutes mutes;
  mutes.set({.app = "chat", .name = "Chat", .untilEpochSec = 100}, 0);
  TEST_CHECK(mutes.find("chat", 99) != nullptr);
  TEST_CHECK(mutes.find("chat", 100) == nullptr); // its end time ends it
  TEST_CHECK(mutes.find("mail", 0) == nullptr);
  mutes.set({.app = "chat", .name = "Chat", .untilEpochSec = {}}, 0); // a new choice replaces the old
  TEST_CHECK(mutes.active(1'000'000).size() == 1);
  mutes.set({.app = "", .name = "Nobody", .untilEpochSec = {}}, 0); // no name to match by: nothing to hold
  TEST_CHECK(mutes.active(0).size() == 1);

  // A restart keeps them; one that ran out meanwhile, or whose end is damaged, does not come back.
  mutes.set({.app = "mail", .name = "Mail\tand\nmore", .untilEpochSec = 500}, 0);
  mutes.set({.app = "news", .name = "News", .untilEpochSec = 200}, 0);
  AppMutes restored;
  restored.restore(mutes.store() + "broken\t12x\tBroken\nnofields\n\tx\ty\n", 300);
  TEST_CHECK(restored.active(300).size() == 2);
  TEST_CHECK(restored.find("chat", 300) != nullptr && !restored.find("chat", 300)->untilEpochSec.has_value());
  TEST_CHECK(restored.find("mail", 300) != nullptr && restored.find("mail", 300)->untilEpochSec == 500);
  TEST_CHECK(restored.find("mail", 300)->name == "Mail and more");
  TEST_CHECK(restored.remove("mail") && !restored.remove("mail"));

  // A stored mute of Link as a whole holds every app of the phone, until the user takes it back from one of them.
  AppMutes phone;
  phone.restore("org.andromeda.link\t\tWhatsApp\n", 0);
  const std::string chat = AppMutes::identity("org.andromeda.Link", "WhatsApp");
  TEST_CHECK(phone.find(chat, 0) != nullptr && phone.find("slack", 0) == nullptr);
  TEST_CHECK(phone.remove(chat) && phone.find(chat, 0) == nullptr);
  phone.set({.app = AppMutes::identity("org.andromeda.Link", "Link"), .name = "Link", .untilEpochSec = {}}, 0);
  TEST_CHECK(phone.find(chat, 0) == nullptr); // Link's own words only

  // The next morning is always ahead, and at 8:00.
  const std::time_t now = std::time(nullptr);
  const auto morning = static_cast<std::time_t>(nextMorning(now));
  std::tm local{};
  localtime_r(&morning, &local);
  TEST_CHECK(morning > now && local.tm_hour == 8 && local.tm_min == 0);

  // The manager saves on each change, and only on a change.
  NotificationManager manager;
  int saves = 0;
  manager.setMutesChangedCallback([&saves] { ++saves; });
  manager.muteApp({.app = "chat", .name = "Chat", .untilEpochSec = {}});
  TEST_CHECK(saves == 1 && manager.appMute("chat") != nullptr && manager.mutedApps().size() == 1);
  manager.unmuteApp("mail");
  TEST_CHECK(saves == 1);
  manager.unmuteApp("chat");
  TEST_CHECK(saves == 2 && manager.appMute("chat") == nullptr);

  // A quiet app's notification reaches the list without a banner; a critical one still shows its banner.
  int shown = 0;
  manager.addEventCallback([&shown](const Notification&, NotificationEvent event) { shown += event == NotificationEvent::Added; });
  int posted = 0; // each with its own words: the manager drops a repeat within moments
  const auto post = [&manager, &posted](Urgency urgency) {
    return manager.addOrReplace(NotificationRequest{
        .appName = "Chat", .summary = "hi " + std::to_string(++posted), .urgency = urgency, .timeout = 0, .category = "im.received"
    });
  };
  manager.muteApp({.app = "chat", .name = "Chat", .untilEpochSec = {}});
  const std::uint32_t quiet = post(Urgency::Normal);
  TEST_CHECK(shown == 0 && manager.findHistoryEntry(quiet) != nullptr);
  (void)post(Urgency::Critical);
  TEST_CHECK(shown == 1);
  manager.unmuteApp("chat");
  (void)post(Urgency::Normal);
  TEST_CHECK(shown == 2);

  // Nobody wrote it and it asks nothing: the list only, until the user lets its app show pop-ups. A restart keeps that.
  const auto promote = [&manager, &posted] {
    return manager.addOrReplace(NotificationRequest{
        .appName = "Shop", .summary = "Sale " + std::to_string(++posted), .timeout = 0, .transient = true, .category = "promo"
    });
  };
  const std::uint32_t sale = promote();
  TEST_CHECK(shown == 2 && manager.findHistoryEntry(sale) != nullptr);
  manager.setPopupsAllowed({.app = "shop", .name = "Shop", .untilEpochSec = {}}, true);
  (void)promote();
  TEST_CHECK(shown == 3);
  NotificationManager restarted;
  restarted.restorePopupApps(manager.storePopupApps());
  TEST_CHECK(restarted.popupsAllowed("shop") && restarted.popupApps().size() == 1);
  restarted.restorePopupApps("org.andromeda.link\t\tLink\nshop\t\tShop\n"); // never a whole phone at once
  TEST_CHECK(restarted.popupsAllowed("shop") && !restarted.popupsAllowed(chat));
  manager.setPopupsAllowed({.app = "shop", .name = "Shop", .untilEpochSec = {}}, false);
  int listed = 0;
  int updated = 0;
  manager.addEventCallback([&](const Notification&, NotificationEvent event) {
    listed += event == NotificationEvent::Listed;
    updated += event == NotificationEvent::Updated;
  });
  const std::uint32_t last = promote();
  TEST_CHECK(shown == 3 && listed == 1);
  // What shows the list, or a resident task, follows it without a banner too.
  (void)manager.addOrReplace(NotificationRequest{
      .replacesId = last, .appName = "Shop", .summary = "Sale over", .timeout = 0, .transient = true, .category = "promo"
  });
  TEST_CHECK(shown == 3 && listed == 1 && updated == 1);
  return 0;
}
