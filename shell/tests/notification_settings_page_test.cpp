#include "notification/notification_manager.h"
#include "tests/test_check.h"

#include <string>
#include <vector>

// A notification with the x-andromeda-settings-page hint opens that page on its default action; others do not.
int main() {
  NotificationManager manager;
  std::vector<std::string> opened;
  std::vector<std::string> tokens;
  manager.setSettingsPageCallback([&opened, &tokens](const std::string& page, const std::string& token) {
    opened.push_back(page);
    tokens.push_back(token);
  });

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
  TEST_CHECK(opened.size() == 1 && opened[0] == "software-update");
  TEST_CHECK(tokens[0].empty());

  // A click carries its activation token; a command without input carries none.
  const uint32_t clicked = manager.addOrReplace(NotificationRequest{
      .appName = "Software Update",
      .summary = "Software Update",
      .body = "4 updates are available",
      .sender = ":1.7",
      .actions = {"default", "Open"},
      .settingsPage = "software-update",
  });
  TEST_CHECK(manager.invokeAction(clicked, "default", "click-token", true));
  TEST_CHECK(tokens.size() == 2 && tokens[1] == "click-token");
  return 0;
}
