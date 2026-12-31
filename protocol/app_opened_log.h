#pragma once

#include "xdg_dirs.h"
#include <algorithm>
#include <cstdint>
#include <ctime>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

// The day each app was last in front, by its desktop id. The shell writes appOpenedPath() when an app comes to the
// front for the first time on a day; the app store reads it to name the apps nobody opens. Days only, no times, and it
// never leaves the computer.
class AppOpenedLog {
public:
  static constexpr std::int64_t kKeepDays = 400;

  // A local calendar day, counted from 1970.
  static std::int64_t dayOf(std::time_t at) {
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &at);
#else
    localtime_r(&at, &local);
#endif
    // Days from the civil date (Howard Hinnant's algorithm), so a time zone or summer time never shifts one.
    const std::int64_t month = local.tm_mon + 1;
    const std::int64_t year = local.tm_year + 1900 - (month <= 2 ? 1 : 0);
    const std::int64_t era = (year >= 0 ? year : year - 399) / 400;
    const std::int64_t yearOfEra = year - era * 400;
    const std::int64_t dayOfYear = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + local.tm_mday - 1;
    return era * 146097 + yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear - 719468;
  }

  // False when the app was noted on this day already. A clock that was set back moves nothing.
  bool note(const std::string& app, std::int64_t day) {
    if (!m_since.has_value()) {
      m_since = day;
    }
    const auto [it, isNew] = m_days.try_emplace(app, day);
    if (!isNew && it->second >= day) {
      return false;
    }
    it->second = day;
    const std::int64_t from = day - kKeepDays;
    // A dropped app may have been opened before `from`, so the record starts no earlier than that.
    if (std::erase_if(m_days, [from](const auto& entry) { return entry.second < from; }) > 0) {
      m_since = std::max(*m_since, from);
    }
    return true;
  }

  [[nodiscard]] std::optional<std::int64_t> last(const std::string& app) const {
    const auto it = m_days.find(app);
    return it != m_days.end() ? std::optional(it->second) : std::nullopt;
  }

  [[nodiscard]] const std::map<std::string, std::int64_t>& days() const noexcept { return m_days; }

  // The first day of the record: an app that is not in it was not opened since then.
  [[nodiscard]] std::optional<std::int64_t> since() const { return m_since; }

  // Lines "since <day>" and "<day> <app>".
  [[nodiscard]] std::string serialize() const {
    std::ostringstream out;
    if (m_since.has_value()) {
      out << "since " << *m_since << '\n';
    }
    for (const auto& [app, day] : m_days) {
      out << day << ' ' << app << '\n';
    }
    return out.str();
  }

  void parse(std::string_view text) {
    std::istringstream in{std::string(text)};
    std::string line;
    while (std::getline(in, line)) {
      std::istringstream words(line);
      std::int64_t day = 0;
      std::string app;
      if (line.starts_with("since ")) {
        std::string word;
        if (words >> word >> day) {
          m_since = day;
        }
      } else if (words >> day >> app) {
        m_days[app] = day;
      }
    }
  }

private:
  std::map<std::string, std::int64_t> m_days;
  std::optional<std::int64_t> m_since;
};

inline std::string appOpenedPath() {
  return xdg::stateHome() + "/andromeda/app-opened";
}
