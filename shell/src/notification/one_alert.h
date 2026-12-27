#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// An app that is here and on the phone tells the same thing twice: once itself, once through the phone's notifications.
// The first of the two alerts; the other goes to the notification center without a banner or a sound.
class OneAlert {
public:
  static constexpr std::int64_t kTogether = 120; // seconds the two may be apart

  // Which side a notification is from, by the desktop entry it names; None is any other app.
  enum class Side : std::uint8_t { None, Here, Phone };
  [[nodiscard]] static Side side(std::string_view desktopEntry) {
    if (desktopEntry.ends_with(".desktop")) {
      desktopEntry.remove_suffix(8);
    }
    return desktopEntry.starts_with("droiduin-") ? Side::Here
        : desktopEntry == "org.andromeda.Link"   ? Side::Phone
                                                 : Side::None;
  }

  void setOn(bool on) {
    m_on = on;
    m_told.clear();
  }

  // Whether the other side alerted for this already. Call it once for each new alert: it remembers this one.
  [[nodiscard]] bool told(Side from, std::string_view app, std::string_view title, std::int64_t now) {
    if (!m_on || from == Side::None || app.empty() || title.empty()) {
      return false;
    }
    std::erase_if(m_told, [now](const Told& told) { return now - told.at > kTogether || now < told.at; });
    const auto other = std::ranges::find_if(m_told, [&](const Told& told) {
      return told.from != from && told.app == app && told.title == title;
    });
    if (other != m_told.end()) {
      m_told.erase(other); // the next one with this title is news again
      return true;
    }
    if (m_told.size() == kMost) {
      m_told.erase(m_told.begin());
    }
    m_told.push_back({.from = from, .app = std::string(app), .title = std::string(title), .at = now});
    return false;
  }

private:
  static constexpr std::size_t kMost = 64;
  struct Told {
    Side from = Side::None;
    std::string app;
    std::string title;
    std::int64_t at = 0;
  };
  std::vector<Told> m_told;
  bool m_on = true;
};
