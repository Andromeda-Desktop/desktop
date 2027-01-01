#include "notification/notification_manager.h"
#include "dock/dock_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

  uint32_t addExternal(NotificationManager& manager, std::string summary) {
    return manager.addOrReplace(
        NotificationRequest{
            .appName = "history-test",
            .summary = std::move(summary),
            .timeout = 0,
        }
    );
  }

  const NotificationHistoryEntry* findEntry(const NotificationManager& manager, uint32_t id) {
    for (const auto& entry : manager.history()) {
      if (entry.notification.id == id) {
        return &entry;
      }
    }
    return nullptr;
  }

} // namespace

TEST_MAIN(notification_history_dismiss) {
  NotificationManager manager;
  std::vector<std::pair<uint32_t, CloseReason>> closes;
  manager.setCloseCallback([&closes](uint32_t id, CloseReason reason, const std::string&) {
    closes.emplace_back(id, reason);
  });

  const uint32_t firstId = addExternal(manager, "first");
  const uint32_t secondId = addExternal(manager, "second");
  TEST_CHECK(manager.all().size() == 2);
  TEST_CHECK(manager.history().size() == 2);

  // Dismissing hides the toast but keeps the history entry, in place and unread.
  TEST_CHECK(manager.close(firstId, CloseReason::Dismissed));
  TEST_CHECK(manager.all().size() == 1);
  TEST_CHECK(manager.all().front().id == secondId);
  TEST_CHECK(manager.history().size() == 2);
  TEST_CHECK(manager.history().front().notification.id == firstId);

  const NotificationHistoryEntry* dismissed = findEntry(manager, firstId);
  TEST_CHECK(dismissed != nullptr);
  TEST_CHECK(!dismissed->active);
  TEST_CHECK(dismissed->closeReason == CloseReason::Dismissed);
  TEST_CHECK(!dismissed->seen);
  TEST_CHECK(manager.hasUnreadNotificationHistory());

  // The owner app still learns about the dismissal immediately.
  TEST_CHECK(closes.size() == 1);
  TEST_CHECK(closes.front().first == firstId);
  TEST_CHECK(closes.front().second == CloseReason::Dismissed);

  // Expiring behaves the same way, and also keeps the arrival order.
  TEST_CHECK(manager.close(secondId, CloseReason::Expired));
  TEST_CHECK(manager.all().empty());
  TEST_CHECK(manager.history().size() == 2);
  TEST_CHECK(manager.history().back().notification.id == secondId);
  TEST_CHECK(manager.history().back().closeReason == CloseReason::Expired);

  manager.markNotificationHistorySeen();
  TEST_CHECK(!manager.hasUnreadNotificationHistory());

  // Only explicit history removal deletes entries.
  manager.removeHistoryEntry(firstId);
  TEST_CHECK(manager.history().size() == 1);
  TEST_CHECK(findEntry(manager, firstId) == nullptr);
  manager.clearHistory();
  TEST_CHECK(manager.history().empty());

  // Filtered-out senders stay out of history when dismissed.
  manager.setFilters({NotificationFilter{
      .name = "no-history",
      .match = "history-test",
      .saveHistory = false,
  }});
  const uint32_t filteredId = addExternal(manager, "filtered");
  TEST_CHECK(manager.history().empty());
  TEST_CHECK(manager.close(filteredId, CloseReason::Dismissed));
  TEST_CHECK(manager.history().empty());

  // Opting out removes dismissed notifications, including their unread state, but does not affect expirations.
  NotificationManager discardManager;
  std::vector<std::pair<uint32_t, CloseReason>> discardCloses;
  int unreadStateChanges = 0;
  discardManager.setKeepDismissedInHistory(false);
  discardManager.setCloseCallback([&discardCloses](uint32_t id, CloseReason reason, const std::string&) {
    discardCloses.emplace_back(id, reason);
  });
  discardManager.setStateCallback([&unreadStateChanges]() { ++unreadStateChanges; });

  const uint32_t discardedId = addExternal(discardManager, "discarded");
  TEST_CHECK(discardManager.history().size() == 1);
  TEST_CHECK(discardManager.hasUnreadNotificationHistory());
  TEST_CHECK(discardManager.close(discardedId, CloseReason::Dismissed));
  TEST_CHECK(discardManager.all().empty());
  TEST_CHECK(discardManager.history().empty());
  TEST_CHECK(!discardManager.hasUnreadNotificationHistory());
  TEST_CHECK(discardCloses.size() == 1);
  TEST_CHECK(discardCloses.front().first == discardedId);
  TEST_CHECK(discardCloses.front().second == CloseReason::Dismissed);
  TEST_CHECK(unreadStateChanges == 2);

  const uint32_t expiredId = addExternal(discardManager, "expired");
  TEST_CHECK(discardManager.close(expiredId, CloseReason::Expired));
  TEST_CHECK(discardManager.history().size() == 1);
  TEST_CHECK(findEntry(discardManager, expiredId) != nullptr);
  TEST_CHECK(findEntry(discardManager, expiredId)->closeReason == CloseReason::Expired);

  // A notification withdrawn by its sender stays in history but is no longer unread, whether it was
  // still live or had already expired with a deferred NotificationClosed.
  NotificationManager withdrawManager;
  int withdrawStateChanges = 0;
  withdrawManager.setStateCallback([&withdrawStateChanges]() { ++withdrawStateChanges; });

  const uint32_t liveId = addExternal(withdrawManager, "live");
  TEST_CHECK(withdrawStateChanges == 1);
  TEST_CHECK(withdrawManager.close(liveId, CloseReason::ClosedByCall));
  TEST_CHECK(findEntry(withdrawManager, liveId) != nullptr);
  TEST_CHECK(findEntry(withdrawManager, liveId)->seen);
  TEST_CHECK(!withdrawManager.hasUnreadNotificationHistory());
  TEST_CHECK(withdrawStateChanges == 2);

  const uint32_t pendingId = withdrawManager.addOrReplace(
      NotificationRequest{
          .appName = "history-test",
          .summary = "pending",
          .timeout = 0,
          .actions = {"default", "Open"},
      }
  );
  TEST_CHECK(withdrawManager.close(pendingId, CloseReason::Expired));
  TEST_CHECK(withdrawManager.hasPendingDBusClose(pendingId));
  TEST_CHECK(withdrawManager.hasUnreadNotificationHistory());
  TEST_CHECK(withdrawStateChanges == 3);
  TEST_CHECK(withdrawManager.close(pendingId, CloseReason::ClosedByCall));
  TEST_CHECK(!withdrawManager.hasPendingDBusClose(pendingId));
  TEST_CHECK(findEntry(withdrawManager, pendingId) != nullptr);
  TEST_CHECK(findEntry(withdrawManager, pendingId)->seen);
  TEST_CHECK(!withdrawManager.hasUnreadNotificationHistory());
  TEST_CHECK(withdrawStateChanges == 4);

  // An expired one with actions waits for its history entry; without an entry it reports at once, and once.
  NotificationManager expiryManager;
  std::vector<std::pair<uint32_t, CloseReason>> expiryCloses;
  expiryManager.setCloseCallback([&expiryCloses](uint32_t id, CloseReason reason, const std::string&) {
    expiryCloses.emplace_back(id, reason);
  });
  const auto addWithAction = [&expiryManager](std::string summary, bool transient) {
    return expiryManager.addOrReplace(
        NotificationRequest{
            .appName = "history-test",
            .summary = std::move(summary),
            .transient = transient,
            .actions = {"default", "Open"},
            .category = "im.received", // it shows a banner, so a transient one needs no place in the list
        }
    );
  };
  const uint32_t keptId = addWithAction("kept", false);
  const uint32_t transientId = addWithAction("transient", true);
  TEST_CHECK(expiryManager.close(keptId, CloseReason::Expired) && expiryCloses.empty());
  TEST_CHECK(expiryManager.close(transientId, CloseReason::Expired));
  TEST_CHECK(!expiryManager.hasPendingDBusClose(transientId));
  TEST_CHECK(expiryCloses.size() == 1 && expiryCloses.front() == std::pair(transientId, CloseReason::Expired));
  expiryManager.flushPersistedHistory();
  TEST_CHECK(expiryCloses.size() == 2 && expiryCloses.back().first == keptId);

  // Cleared while it is live, a notification stays live and out of the history: its close does not bring it back as
  // unread, one by one or all at once, and its app still hears of the close.
  NotificationManager clearManager;
  int clearCloses = 0;
  clearManager.setCloseCallback([&clearCloses](uint32_t, CloseReason, const std::string&) { ++clearCloses; });
  // A chat's next message after its banner timed out takes the old card's place, with and without buttons.
  for (const bool buttons : {false, true}) {
    NotificationManager chats;
    const auto post = [&](uint32_t replaces, std::string body, std::string owner) {
      return chats.addOrReplace(
          NotificationRequest{
              .replacesId = replaces,
              .appName = "chat",
              .summary = "Amay",
              .body = std::move(body),
              .owner = {.kind = NotificationOwner::Kind::App, .id = std::move(owner)},
              .actions = buttons ? std::vector<std::string>{"phone:1", "Mark as read"} : std::vector<std::string>{},
          }
      );
    };
    const uint32_t old = post(0, "one", "link");
    TEST_CHECK(chats.close(old, CloseReason::Expired));
    const uint32_t other = post(old, "two", "stranger");
    TEST_CHECK(chats.history().size() == 2);
    const uint32_t next = post(old, "one\ntwo", "link");
    TEST_CHECK(next != old && next != other);
    TEST_CHECK(chats.history().size() == 2);
    TEST_CHECK(findEntry(chats, old) == nullptr);
    TEST_CHECK(chats.history().back().notification.body == "one\ntwo" && !chats.history().back().seen);
  }

  for (const CloseReason reason : {CloseReason::Expired, CloseReason::Dismissed, CloseReason::ClosedByCall}) {
    const uint32_t oneId = addExternal(clearManager, "one by one");
    clearManager.removeHistoryEntry(oneId);
    const uint32_t allId = addExternal(clearManager, "all at once");
    clearManager.clearHistory();
    TEST_CHECK(clearManager.all().size() == 2 && clearCloses == 0);
    TEST_CHECK(clearManager.close(oneId, reason) && clearManager.close(allId, reason));
    TEST_CHECK(clearManager.history().empty() && !clearManager.hasUnreadNotificationHistory());
    TEST_CHECK(clearCloses == 2);
    clearCloses = 0;
  }

  // The next step of a cleared task stays out too; new words under its id are a new notification.
  const auto copyStep = [&clearManager](uint32_t replaces, std::string summary, std::optional<float> progress) {
    return clearManager.addOrReplace(
        NotificationRequest{
            .replacesId = replaces,
            .appName = "history-test",
            .summary = std::move(summary),
            .timeout = 0,
            .progress = progress,
        }
    );
  };
  const uint32_t copyId = copyStep(0, "Copying", 0.2F);
  TEST_CHECK(copyStep(copyId, "Copying", 0.4F) == copyId && clearManager.history().size() == 1);
  clearManager.clearHistory();
  TEST_CHECK(copyStep(copyId, "Copying", 0.6F) == copyId && clearManager.history().empty());
  TEST_CHECK(copyStep(copyId, "Copying", 0.8F) == copyId && clearManager.history().empty());
  TEST_CHECK(copyStep(copyId, "Copied", std::nullopt) == copyId && findEntry(clearManager, copyId) != nullptr);

  // The dock counts what is unread for an app by its id, also for one that ends in ".desktop" by itself.
  NotificationManager dockManager;
  for (const char* entry : {"org.telegram.desktop", "org.telegram.desktop.desktop", "krita.desktop"}) {
    dockManager.addOrReplace(
        NotificationRequest{.appName = "chat", .summary = entry, .timeout = 0, .desktopEntry = std::string(entry)}
    );
  }
  TEST_CHECK(shell::dock::unreadCount(dockManager, "org.telegram.desktop", "") == 2);
  TEST_CHECK(shell::dock::unreadCount(dockManager, "krita", "") == 1);
  return 0;
}
