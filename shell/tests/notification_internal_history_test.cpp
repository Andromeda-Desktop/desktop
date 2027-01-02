#include "notification/notification_manager.h"
#include "notification/notifications.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <iostream>
#include <nlohmann/json.hpp>
#include <optional>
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

  const NotificationHistoryEntry* historyEntry(const NotificationManager& manager, std::uint32_t id) {
    const auto& history = manager.history();
    const auto it =
        std::ranges::find(history, id, [](const NotificationHistoryEntry& entry) { return entry.notification.id; });
    return it == history.end() ? nullptr : &*it;
  }

  bool historyContains(const NotificationManager& manager, std::string_view summary) {
    const auto& history = manager.history();
    return std::ranges::any_of(history, [summary](const NotificationHistoryEntry& entry) {
      return entry.notification.summary == summary;
    });
  }

} // namespace

TEST_MAIN(notification_internal_history) {
  bool ok = true;
  NotificationManager manager;

  const auto addInternal = [&manager](std::string summary, bool persist, Urgency urgency = Urgency::Normal) {
    return manager.addInternal(
        {.appName = "calendar-test",
         .summary = std::move(summary),
         .target = NoticeTarget::Nothing{},
         .urgency = urgency,
         .persistInHistory = persist}
    );
  };

  // An internal notification stays toast-only by default, the pre-existing behavior.
  (void)addInternal("transient-alert", false);
  ok = check(!historyContains(manager, "transient-alert"), "an internal notification was persisted without opting in")
      && ok;

  // A one-shot internal alert (calendar reminder) opts in and survives being missed.
  (void)addInternal("calendar-reminder", true);
  ok =
      check(historyContains(manager, "calendar-reminder"), "an opted-in internal notification was not persisted") && ok;

  // A low one shows no banner, so the list keeps it whatever its sender says.
  {
    std::vector<NotificationEvent> events;
    const int token = manager.addEventCallback([&events](const Notification&, NotificationEvent event) { events.push_back(event); });
    (void)addInternal("low-urgency", false, Urgency::Low);
    manager.removeEventCallback(token);
    ok = check(events == std::vector{NotificationEvent::Listed}, "a low urgency notification showed a banner") && ok;
    ok = check(historyContains(manager, "low-urgency"), "a low urgency notification was lost") && ok;
  }

  // Calendar reminders emit timeout 0, which must mean "never expires" so they survive the user
  // stepping away from the desk.
  {
    const auto id = manager.addInternal(
        {.appName = "calendar-test",
         .summary = "sticky-reminder",
         .target = NoticeTarget::Nothing{},
         .timeout = 0,
         .persistInHistory = true}
    );
    bool foundPersistent = false;
    for (const Notification& n : manager.all()) {
      if (n.id == id) {
        foundPersistent = !n.expiryTime.has_value();
      }
    }
    ok = check(foundPersistent, "a zero timeout reminder was given an expiry and would auto-dismiss") && ok;
    ok = check(manager.expiredIds().empty(), "a persistent reminder was reported as expired") && ok;
  }

  // The shell's buttons run their code in-process, not over D-Bus: there is no client to receive ActionInvoked.
  {
    std::string externalKey;
    int ran = 0;
    manager.setActionInvokeCallback(
        [&externalKey](uint32_t, const std::string& key, const std::string&, const std::string&) { externalKey = key; }
    );

    const auto internalId = manager.addInternal(
        {.appName = "calendar-test",
         .summary = "clickable-reminder",
         .target = NoticeTarget::Nothing{},
         .buttons = {{"default", "Open", NoticeCode([&ran](std::uint32_t, const std::string&) { ++ran; })}},
         .persistInHistory = true}
    );
    ok = check(
             manager.invokeAction(internalId, "default", false),
             "a default action on an internal notification "
             "could not be invoked"
         )
        && ok;
    ok = check(ran == 1, "an internal notification action was not dispatched in-process") && ok;
    ok = check(externalKey.empty(), "an internal notification action leaked to the D-Bus callback") && ok;

    // External notifications keep going to the D-Bus callback.
    const auto externalId = manager.addOrReplace(
        NotificationRequest{.appName = "other-app", .summary = "external-clickable", .actions = {"default", "Open"}}
    );
    ok = check(manager.invokeAction(externalId, "default", false), "an external default action could not be invoked")
        && ok;
    ok = check(externalKey == "default", "an external notification action stopped reaching the D-Bus callback") && ok;

    manager.setActionInvokeCallback(nullptr);
  }

  // Every kind of target survives being saved and reaches the opener once, from the popup and from the history.
  {
    const std::vector<NoticeTarget> targets{
        NoticeTarget::File{"/tmp/clip.mp4"},
        NoticeTarget::InFolder{{"/tmp/a.jpg", "/tmp/b c.jpg"}},
        NoticeTarget::SettingsPage{"sound"},
        NoticeTarget::App{"dev.andromeda.Notes"},
        NoticeTarget::AppAction{"dev.andromeda.Notes", "open-note", {"/tmp/n.md", "3", "call \"Anna\""}},
        NoticeTarget::AppAction{"dev.andromeda.Notes", "today", {}},
        NoticeTarget::Activity{"org.example.Sync"},
        NoticeTarget::NotificationPanel{},
        NoticeTarget::Link{"https://example.org"},
        NoticeTarget::Nothing{},
    };
    std::vector<NoticeTarget> opened;
    manager.setTargetOpener([&opened](const NoticeTarget& target, const std::string&, bool) {
      opened.push_back(target);
    });
    int posted = 0;
    for (const NoticeTarget& target : targets) {
      ok = check(notice_target::fromJson(notice_target::toJson(target)) == target, "a saved target changed") && ok;
      for (const bool fromHistory : {false, true}) {
        const auto id = manager.addInternal(
            {.appName = "target-test",
             .summary = std::format("target {}", posted++),
             .target = target,
             .persistInHistory = true}
        );
        if (fromHistory) {
          (void)manager.close(id, CloseReason::Expired);
        }
        opened.clear();
        const bool invoked = manager.invokeAction(id, "default", "token", true);
        ok = check(invoked != target.nothing(), "a tap did the wrong thing for its target") && ok;
        const std::vector<NoticeTarget> expected =
            target.nothing() ? std::vector<NoticeTarget>{} : std::vector<NoticeTarget>{target};
        ok = check(opened == expected, "the opener did not get the target once") && ok;
      }
    }
    ok = check(
             notice_target::fromJson({{"kind", "from-a-newer-version"}, {"value", "x"}}).nothing(),
             "an unknown saved target did not become nothing"
         )
        && ok;
  }

  // Dismissal is the only way a timeout-0 reminder can close, so it must not take the history entry
  // with it; otherwise opting into history buys nothing for exactly the notifications that need it.
  // Dismissal keeps history for every notification now (see notification_history_dismiss_test), so this
  // guards the retention path specifically for an entry that is only in history because of the flag.
  {
    const auto stickyId = manager.addInternal(
        {.appName = "calendar-test",
         .summary = "dismissed-reminder",
         .target = NoticeTarget::Nothing{},
         .timeout = 0,
         .persistInHistory = true}
    );
    ok = check(manager.close(stickyId, CloseReason::Dismissed), "a persistent reminder could not be dismissed") && ok;
    ok = check(historyContains(manager, "dismissed-reminder"), "dismissing a persistent reminder erased its history")
        && ok;
    ok = check(!historyEntry(manager, stickyId)->active, "a dismissed reminder was still marked active in history")
        && ok;
  }

  // A reminder counting down rewrites its own body. That must reach the history record without
  // reordering it, resetting its age, or marking an already-seen entry unread again.
  {
    const auto id = manager.addInternal(
        {.appName = "calendar-test",
         .summary = "countdown",
         .body = "Starts in 10 min",
         .target = NoticeTarget::Nothing{},
         .timeout = 0,
         .persistInHistory = true}
    );
    (void)manager.addOrReplace(NotificationRequest{.appName = "other-app", .summary = "arrived-later"});
    const auto* before = historyEntry(manager, id);
    ok = check(before != nullptr, "a persistent reminder never reached history") && ok;
    const auto receivedAt = before != nullptr ? before->notification.receivedTime : TimePoint{};

    ok = check(manager.updateBody(id, "Starts now"), "updateBody rejected a live notification") && ok;
    const auto* after = historyEntry(manager, id);
    ok = check(after != nullptr && after->notification.body == "Starts now", "updateBody did not reach history") && ok;
    ok = check(after != nullptr && after->notification.receivedTime == receivedAt, "updateBody aged the notification")
        && ok;
    ok = check(
             manager.history().back().notification.summary == "arrived-later",
             "updateBody shoved the reminder back to the top of the notification list"
         )
        && ok;

    // A dismissed reminder must report as gone, or the caller would resurrect it as a new toast.
    ok = check(manager.close(id, CloseReason::Dismissed), "the countdown reminder could not be dismissed") && ok;
    ok = check(!manager.updateBody(id, "Starts now"), "updateBody accepted a dismissed notification") && ok;
    ok = check(!manager.updateBody(0xDEADBEEF, "nobody"), "updateBody accepted an unknown id") && ok;
  }

  // The shell's own message can bring an icon; without one it has none, and the bell shows.
  const auto iconOf = [&manager](std::string_view summary) {
    const auto it = std::ranges::find(manager.all(), summary, &Notification::summary);
    return it != manager.all().end() ? it->icon : std::optional<std::string>("no such message");
  };
  notify::setInstance(&manager);
  notify::info("App Store", "Krita is installed", "Find it in search", NoticeTarget::Nothing{}, "/icons/krita.png");
  notify::info("App Store", "Without an icon", "", NoticeTarget::Nothing{});
  ok = check(iconOf("Krita is installed") == "/icons/krita.png", "a message lost its icon") && ok;
  ok = check(!iconOf("Without an icon").has_value(), "a message got an icon it did not bring") && ok;
  notify::setInstance(nullptr);

  // External notifications are unaffected.
  (void)manager.addOrReplace(NotificationRequest{.appName = "other-app", .summary = "external"});
  ok = check(historyContains(manager, "external"), "an external notification stopped being persisted") && ok;

  return ok ? 0 : 1;
}
