#pragma once

#include "notification/notification.h"

#include <optional>
#include <string>
#include <string_view>

// A call in an app on this computer, as its notification tells it: the category call.incoming or call.ongoing, and its
// buttons. An incoming one without a button that answers is no call to the desktop, its banner has what the app offers.
struct AppCall {
  std::uint32_t notification = 0;
  std::string caller;
  std::string app;
  bool ringing = false;
  // Keys of the notification's buttons; empty: it has none.
  std::string answer;
  std::string end; // decline while it rings, else hang up
  bool opens = false; // it has a tap
  std::string desktopEntry;

  bool operator==(const AppCall&) const = default;
};

[[nodiscard]] std::optional<AppCall> appCall(const Notification& notification);

// Whether two calls are one that rings in the same app on the phone and here; either may not know the caller.
[[nodiscard]] bool sameCall(std::string_view app, std::string_view caller, std::string_view otherApp, std::string_view otherCaller);
