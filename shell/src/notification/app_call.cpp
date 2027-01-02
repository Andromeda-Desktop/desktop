#include "notification/app_call.h"

#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <ranges>
#include <string_view>

namespace {

  constexpr std::array<std::string_view, 2> kAnswers{"answer", "accept"};
  constexpr std::array<std::string_view, 5> kEnds{"decline", "reject", "hangup", "hang-up", "hang_up"};

  template <std::size_t N> std::string keyWith(const Notification& notification, const std::array<std::string_view, N>& words) {
    for (std::size_t i = 0; i + 1 < notification.actions.size(); i += 2) {
      const std::string key = StringUtils::toLower(notification.actions[i]);
      if (std::ranges::any_of(words, [&key](std::string_view word) { return key.contains(word); })) {
        return notification.actions[i];
      }
    }
    return {};
  }

} // namespace

std::optional<AppCall> appCall(const Notification& notification) {
  const bool ringing = notification.category == "call.incoming";
  if (notification.origin == NotificationOrigin::Internal || (!ringing && notification.category != "call.ongoing")) {
    return std::nullopt;
  }
  AppCall call{
      .notification = notification.id,
      .caller = notification.summary,
      .app = notification.appName,
      .ringing = ringing,
      .answer = ringing ? keyWith(notification, kAnswers) : std::string(),
      .end = keyWith(notification, kEnds),
      .opens = hasAction(notification, "default"),
      .desktopEntry = notification.desktopEntry.value_or(""),
  };
  if (ringing && call.answer.empty()) {
    return std::nullopt;
  }
  return call;
}

bool sameCall(std::string_view app, std::string_view caller, std::string_view otherApp, std::string_view otherCaller) {
  return !app.empty()
      && StringUtils::toLower(app) == StringUtils::toLower(otherApp)
      && (caller.empty() || otherCaller.empty() || caller == otherCaller);
}
