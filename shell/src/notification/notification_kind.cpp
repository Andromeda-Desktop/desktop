#include "notification/notification_kind.h"

#include "notification/verification_code.h"

#include <algorithm>
#include <array>
#include <cstddef>

namespace {

  char lowerChar(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

  std::string lower(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), lowerChar);
    return out;
  }

  // One of the words of `text` ("com.instagram.android", "WhatsApp Business") is in `names`.
  template <std::size_t N> bool hasWord(std::string_view text, const std::array<std::string_view, N>& names) {
    const auto inWord = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); };
    for (std::size_t at = 0; at < text.size();) {
      std::size_t end = at;
      while (end < text.size() && inWord(text[end])) {
        ++end;
      }
      const std::string_view word = text.substr(at, end - at);
      if (std::ranges::any_of(names, [word](std::string_view name) {
            return std::ranges::equal(word, name, {}, lowerChar);
          })) {
        return true;
      }
      at = end + 1;
    }
    return false;
  }

  // `category` is one of `names` or below it: "call" and "call.incoming".
  template <std::size_t N> bool under(std::string_view category, const std::array<std::string_view, N>& names) {
    return std::ranges::any_of(names, [category](std::string_view name) {
      return category == name || (category.starts_with(name) && category[name.size()] == '.');
    });
  }

  constexpr std::array<std::string_view, 9> kAlertCategories{
      "call", "missed_call", "alarm", "event", "reminder", "device.warning", "weather.warning", "cellbroadcast", "os.battery"
  };
  constexpr std::array<std::string_view, 2> kMessageCategories{"msg", "im"};
  constexpr std::array<std::string_view, 1> kMailCategories{"email"};
  constexpr std::array<std::string_view, 7> kChatApps{
      "whatsapp", "telegram", "signal", "discord", "slack", "messenger", "element"
  };
  constexpr std::array<std::string_view, 8> kSocialApps{
      "instagram", "facebook", "tiktok", "snapchat", "twitter", "reddit", "threads", "linkedin"
  };
  // How a line starts, or ends after a name of any form, that a social app posts although nobody wrote a message.
  constexpr std::array<std::string_view, 12> kShared{
      "sent you a reel", "sent a reel", "sent you a post", "sent a post", "sent you a video", "shared a post",
      "shared a reel", "shared a story", "shared a video", "reacted ", "liked your ", "liked a message"
  };

  // A chat's body lists its messages, newest last, each after "Sender: " or, in the app's own words, after the sender.
  bool sharesOnly(std::string_view summary, std::string_view body) {
    while (body.ends_with('\n')) {
      body.remove_suffix(1);
    }
    const std::size_t at = body.rfind('\n');
    const std::string newest = lower(at == std::string_view::npos ? body : body.substr(at + 1));
    const auto shares = [](std::string_view text) {
      return std::ranges::any_of(kShared, [text](std::string_view start) {
        return text.starts_with(start) || text.ends_with(start);
      });
    };
    const auto afterName = [&shares](std::string_view text, std::string_view name) {
      return !name.empty() && text.starts_with(name) && text.substr(name.size()).starts_with(' ')
          && shares(text.substr(name.size() + 1));
    };
    const std::string_view line = newest;
    if (shares(line) || afterName(line, lower(summary))) {
      return true;
    }
    const std::size_t colon = line.find(": ");
    if (colon == std::string_view::npos) {
      return false;
    }
    const std::string_view text = line.substr(colon + 2);
    return shares(text) || afterName(text, line.substr(0, colon));
  }

  bool takesReply(std::span<const std::string> actions) {
    for (std::size_t i = 0; i + 1 < actions.size(); i += 2) {
      if (actions[i] == "inline-reply") {
        return true;
      }
    }
    return false;
  }

} // namespace

NotificationKind notificationKind(const NotificationKindFields& f) {
  // The desktop's own word answers something the user just did; what nobody asked for (a tip) it sends with low urgency.
  if ((f.origin == NotificationOrigin::Internal && f.urgency != Urgency::Low) || f.urgency == Urgency::Critical
      || under(f.category, kAlertCategories)
      || findVerificationCode(f.summary, f.body).has_value()) {
    return NotificationKind::Alert;
  }
  if (f.urgency == Urgency::Low || under(f.category, kMailCategories)) {
    return NotificationKind::Quiet;
  }
  const bool written = under(f.category, kMessageCategories) || takesReply(f.actions);
  if (hasWord(f.appName, kSocialApps) || hasWord(f.desktopEntry, kSocialApps)) {
    return written && !sharesOnly(f.summary, f.body) ? NotificationKind::Message : NotificationKind::Quiet;
  }
  if (written || (f.category.empty() && (hasWord(f.appName, kChatApps) || hasWord(f.desktopEntry, kChatApps)))) {
    return NotificationKind::Message;
  }
  // Scripts of the user, and the desktop's apps, which speak for what the user runs in them.
  if (f.category.empty() && (f.appName == "notify-send" || f.desktopEntry.starts_with("dev.andromeda."))) {
    return NotificationKind::Alert;
  }
  return NotificationKind::Quiet;
}

NotificationKind notificationKind(const Notification& n) {
  return notificationKind(NotificationKindFields{
      .origin = n.origin,
      .urgency = n.urgency,
      .appName = n.appName,
      .desktopEntry = n.desktopEntry.has_value() ? std::string_view(*n.desktopEntry) : std::string_view{},
      .category = n.category.has_value() ? std::string_view(*n.category) : std::string_view{},
      .summary = n.summary,
      .body = n.body,
      .actions = n.actions,
  });
}
