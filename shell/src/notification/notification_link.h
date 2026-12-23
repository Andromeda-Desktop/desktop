#pragma once

#include <optional>
#include <string>
#include <string_view>

struct Notification;

// The web link in a notification's text, for its Open action.
struct NotificationLink {
  std::string url;  // http or https only
  std::string site; // the host the link really goes to, for the button: no user part, no "www."
};

// The address behind the first <a href="..."> of a body with markup, before the tags are dropped; empty when none is a
// web link.
[[nodiscard]] std::string linkInMarkup(std::string_view markup);

// None while the content is hidden (a shared screen).
[[nodiscard]] std::optional<NotificationLink> notificationLink(const Notification& notification);

// The action key of that Open action on banners and notification center cards; never sent to the app.
inline constexpr std::string_view kOpenLinkAction = "x-andromeda-open-link";
