#include "notification/notification_kind.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>
#include <vector>

TEST_MAIN(notification_kind) {
  using Kind = NotificationKind;
  const auto kind = [](const NotificationKindFields& fields) { return notificationKind(fields); };
  const std::vector<std::string> reply{"inline-reply", "Reply"};
  const std::string_view link = "org.andromeda.Link";

  // A phone without the category still marks a chat by its reply button.
  TEST_CHECK(kind({.appName = "WhatsApp", .desktopEntry = link, .body = "Amay: hi", .actions = reply}) == Kind::Message);
  TEST_CHECK(kind({.appName = "Telegram Desktop", .category = "im.received"}) == Kind::Message);
  TEST_CHECK(kind({.appName = "Slack", .desktopEntry = "slack"}) == Kind::Message);
  TEST_CHECK(kind({.appName = "Files", .desktopEntry = "io.elementary.files"}) == Kind::Quiet);

  // Instagram: a written message interrupts, a shared reel does not, whatever came before it.
  TEST_CHECK(kind({.appName = "Instagram", .desktopEntry = link, .body = "Srijal: hey", .actions = reply}) == Kind::Message);
  TEST_CHECK(
      kind({.appName = "Instagram", .desktopEntry = link, .body = "Srijal: hey\nSrijal: Sent you a reel", .actions = reply})
      == Kind::Quiet
  );
  TEST_CHECK(kind({.appName = "Instagram", .desktopEntry = link, .body = "New posts for you"}) == Kind::Quiet);

  TEST_CHECK(kind({.appName = "Calendar", .desktopEntry = link, .category = "event"}) == Kind::Alert);
  TEST_CHECK(kind({.appName = "Bank", .desktopEntry = link, .body = "Your verification code is 482913"}) == Kind::Alert);
  TEST_CHECK(kind({.appName = "Gmail", .desktopEntry = link, .category = "email", .actions = reply}) == Kind::Quiet);
  TEST_CHECK(kind({.appName = "Shop", .desktopEntry = link, .category = "promo"}) == Kind::Quiet);
  TEST_CHECK(kind({.appName = "Google Chrome", .desktopEntry = "google-chrome"}) == Kind::Quiet);

  // The system part: health tips are low, warnings carry their category.
  TEST_CHECK(kind({.urgency = Urgency::Low, .appName = "Andromeda"}) == Kind::Quiet);
  TEST_CHECK(kind({.appName = "Andromeda", .category = "device.warning"}) == Kind::Alert);
  TEST_CHECK(kind({.urgency = Urgency::Critical, .appName = "Andromeda"}) == Kind::Alert);
  TEST_CHECK(kind({.origin = NotificationOrigin::Internal, .urgency = Urgency::Low}) == Kind::Alert);
  TEST_CHECK(kind({.appName = "notify-send"}) == Kind::Alert);
  return 0;
}
