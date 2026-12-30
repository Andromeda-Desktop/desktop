#include "notification/notification_manager.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>
#include <vector>

// A notification with the x-andromeda-settings-page hint opens that page on its default action; others do not.
// A click's own activation token goes to the notification's owner, never to Settings.
TEST_MAIN(notification_settings_page) {
  NotificationManager manager;
  std::vector<NoticeTarget> opened;
  std::vector<bool> userInput;
  std::vector<std::string> ownerTokens;
  std::vector<std::string> openerTokens;
  manager.setTargetOpener([&](const NoticeTarget& target, const std::string& token, bool fromUser) {
    opened.push_back(target);
    openerTokens.push_back(token);
    userInput.push_back(fromUser);
  });
  manager.setActionInvokeCallback(
      [&ownerTokens](uint32_t, const std::string&, const std::string& token, const std::string&) {
        ownerTokens.push_back(token);
      }
  );

  const uint32_t update = manager.addOrReplace(NotificationRequest{
      .appName = "Software Update",
      .summary = "Software Update",
      .body = "3 updates are available",
      .sender = ":1.7",
      .actions = {"default", "Open"},
      .settingsPage = "software-update",
  });
  const uint32_t plain = manager.addOrReplace(NotificationRequest{
      .appName = "chat-app",
      .summary = "msg",
      .body = "hi",
      .sender = ":1.8",
      .actions = {"default", "Open"},
  });

  TEST_CHECK(manager.invokeAction(plain, "default", true));
  TEST_CHECK(opened.empty());
  TEST_CHECK(manager.invokeAction(update, "default", true));
  TEST_CHECK(opened.size() == 1 && opened[0] == NoticeTarget(NoticeTarget::SettingsPage{"software-update"}));
  TEST_CHECK(!userInput[0]);

  const uint32_t clicked = manager.addOrReplace(NotificationRequest{
      .appName = "Software Update",
      .summary = "Software Update",
      .body = "4 updates are available",
      .sender = ":1.7",
      .actions = {"default", "Open"},
      .settingsPage = "software-update",
  });
  ownerTokens.clear();
  TEST_CHECK(manager.invokeAction(clicked, "default", "click-token", true));
  TEST_CHECK(userInput.size() == 2 && userInput[1]);
  TEST_CHECK(ownerTokens.size() == 1 && ownerTokens[0] == "click-token");
  TEST_CHECK(openerTokens.back().empty());
  return 0;
}
