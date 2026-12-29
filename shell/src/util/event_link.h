#pragma once

#include <string>
#include <string_view>

namespace event_link {

  // Resolve the clickable link from event fields. LOCATION conventionally carries a meeting link;
  // callers put another meeting-specific field such as DESCRIPTION or hangoutLink second, followed
  // by the generic URL property. Only http(s) links survive: remote calendar data is handed to
  // xdg-open, so schemes such as file: or data: must never reach a handler. Returns empty when no
  // field yields a valid link.
  [[nodiscard]] std::string
  resolveEventLink(std::string_view location, std::string_view preferredLink, std::string_view urlProperty);

  // Whether all of `text` is one http(s) address. A link from another device opens only then: other schemes start
  // programs, mount shares or open local files.
  [[nodiscard]] bool isWebLink(std::string_view text);

} // namespace event_link
