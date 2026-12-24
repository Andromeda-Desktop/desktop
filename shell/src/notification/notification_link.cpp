#include "notification/notification_link.h"

#include "calendar/event_link.h"
#include "notification/notification.h"

#include <algorithm>
#include <cctype>
#include <cstddef>

namespace {

  constexpr std::size_t kMaxSite = 24;

  std::string siteOf(std::string_view url) {
    const std::size_t scheme = url.find("://") + 3;
    std::string_view host = url.substr(scheme, url.find_first_of("/?#\\", scheme) - scheme);
    // "https://bank.example@evil.example" goes to evil.example.
    if (const std::size_t at = host.rfind('@'); at != std::string_view::npos) {
      host.remove_prefix(at + 1);
    }
    if (const std::size_t port = host.rfind(':'); port != std::string_view::npos && !host.ends_with(']')) {
      host = host.substr(0, port);
    }
    std::string site(host);
    std::ranges::transform(site, site.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (site.starts_with("www.")) {
      site.erase(0, 4);
    }
    // The end of a host says whose it is, so a long one loses its start.
    if (site.size() > kMaxSite) {
      std::size_t from = site.size() - kMaxSite;
      while (from < site.size() && (static_cast<unsigned char>(site[from]) & 0xC0U) == 0x80U) {
        ++from;
      }
      site = "…" + site.substr(from);
    }
    return site;
  }

} // namespace

std::string linkInMarkup(std::string_view markup) {
  for (std::size_t at = markup.find("<a "); at != std::string_view::npos; at = markup.find("<a ", at + 1)) {
    const std::string_view tag = markup.substr(at, markup.find('>', at) - at);
    const std::size_t href = tag.find("href=");
    if (href == std::string_view::npos || href + 6 >= tag.size()) {
      continue;
    }
    const char quote = tag[href + 5];
    if (quote != '"' && quote != '\'') {
      continue;
    }
    std::string url(tag.substr(href + 6, tag.find(quote, href + 6) - href - 6));
    for (std::size_t amp = url.find("&amp;"); amp != std::string::npos; amp = url.find("&amp;", amp + 1)) {
      url.replace(amp, 5, "&");
    }
    if (std::string link = calendar::resolveEventLink(url, {}, {}); !link.empty()) {
      return link;
    }
  }
  return {};
}

std::optional<NotificationLink> notificationLink(const Notification& notification) {
  if (notification.hideContent) {
    return std::nullopt;
  }
  std::string url = calendar::resolveEventLink(notification.link, notification.body, {});
  if (url.empty()) {
    return std::nullopt;
  }
  std::string site = siteOf(url);
  if (site.empty()) {
    return std::nullopt;
  }
  return NotificationLink{.url = std::move(url), .site = std::move(site)};
}
