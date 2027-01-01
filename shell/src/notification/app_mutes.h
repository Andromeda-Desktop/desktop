#pragma once

#include "notification/focus.h"
#include "notification/notification.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <ctime>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The apps the user quieted from one of their notifications: no banner and no sound, the notification center keeps
// them. A critical notification still shows. Unlike a [[notification.filter]] this is a passing choice, kept as state.
struct AppMute {
  std::string app;  // identity(): what matches a notification
  std::string name; // as shown
  std::optional<std::int64_t> untilEpochSec; // nullopt: until the user takes it back

  bool operator==(const AppMute&) const = default;
};

class AppMutes {
public:
  // The Focus identity (desktop id, else app name) in lower case, so "Slack" and "slack.desktop" are one app.
  [[nodiscard]] static std::string identity(std::string_view desktopEntry, std::string_view appName) {
    // Link speaks for every app of a phone: each is one of its own.
    std::string id = desktopEntry == kLinkDesktopEntry
        ? std::string(kPhoneApp) + std::string(appName)
        : focus::identity(desktopEntry, "", "", appName);
    std::ranges::transform(id, id.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
    return id;
  }

  // The mute that holds `app` at `now`; null when none does.
  [[nodiscard]] const AppMute* find(std::string_view app, std::int64_t now) const {
    const auto own = [&](std::string_view id) -> const AppMute* {
      const auto it = std::ranges::find(m_mutes, id, &AppMute::app);
      return it != m_mutes.end() && !over(*it, now) ? &*it : nullptr;
    };
    const AppMute* mute = own(app);
    return mute == nullptr && app.starts_with(kPhoneApp) ? own(kWholePhone) : mute;
  }
  [[nodiscard]] std::vector<AppMute> active(std::int64_t now) const {
    std::vector<AppMute> out;
    std::ranges::copy_if(m_mutes, std::back_inserter(out), [now](const AppMute& mute) { return !over(mute, now); });
    return out;
  }
  // Replaces an earlier mute of the same app; mutes that ran out go with the change.
  void set(AppMute mute, std::int64_t now) {
    std::erase_if(m_mutes, [&](const AppMute& old) { return old.app == mute.app || over(old, now); });
    if (!mute.app.empty()) {
      m_mutes.push_back(std::move(mute));
    }
  }
  // Takes back all that holds `app`, so for an app of a phone also the mute of the whole phone.
  bool remove(std::string_view app) {
    return std::erase_if(m_mutes, [app](const AppMute& mute) {
             return mute.app == app || (app.starts_with(kPhoneApp) && mute.app == kWholePhone);
           }) > 0;
  }

  // One line per app: identity, end (empty: none) and name, split by tabs.
  [[nodiscard]] std::string store() const {
    const auto field = [](std::string text) {
      std::ranges::replace_if(text, [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
      return text;
    };
    std::string out;
    for (const AppMute& mute : m_mutes) {
      out += field(mute.app) + "\t" + (mute.untilEpochSec.has_value() ? std::to_string(*mute.untilEpochSec) : "") + "\t"
          + field(mute.name) + "\n";
    }
    return out;
  }
  // A damaged line is dropped: kept without its end it would quiet the app for good.
  void restore(std::string_view stored, std::int64_t now) {
    m_mutes.clear();
    while (!stored.empty()) {
      const std::size_t end = stored.find('\n');
      const std::string_view line = stored.substr(0, end);
      stored.remove_prefix(end == std::string_view::npos ? stored.size() : end + 1);
      const std::size_t first = line.find('\t');
      const std::size_t second = first == std::string_view::npos ? first : line.find('\t', first + 1);
      if (second == std::string_view::npos || first == 0) {
        continue;
      }
      AppMute mute{.app = std::string(line.substr(0, first)), .name = std::string(line.substr(second + 1)), .untilEpochSec = {}};
      if (const std::string_view until = line.substr(first + 1, second - first - 1); !until.empty()) {
        std::int64_t at = 0;
        const auto parsed = std::from_chars(until.data(), until.data() + until.size(), at);
        if (parsed.ec != std::errc{} || parsed.ptr != until.data() + until.size()) {
          continue;
        }
        mute.untilEpochSec = at;
      }
      if (!over(mute, now)) {
        set(std::move(mute), now);
      }
    }
  }

  // In a stored list this identity stands for all that Link brings: every app of every phone.
  static constexpr std::string_view kWholePhone = "org.andromeda.link";

private:
  static constexpr std::string_view kPhoneApp = "link:";

  [[nodiscard]] static bool over(const AppMute& mute, std::int64_t now) {
    return mute.untilEpochSec.has_value() && *mute.untilEpochSec <= now;
  }

  std::vector<AppMute> m_mutes;
};

// The next 8:00 local time: "until tomorrow".
[[nodiscard]] inline std::int64_t nextMorning(std::time_t now) {
  std::tm local{};
  localtime_r(&now, &local);
  local.tm_mday += 1;
  local.tm_hour = 8;
  local.tm_min = 0;
  local.tm_sec = 0;
  local.tm_isdst = -1;
  return std::mktime(&local);
}
