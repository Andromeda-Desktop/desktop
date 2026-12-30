#include "shell/settings/settings_when.h"

#include "i18n/i18n.h"

#include <array>
#include <format>

namespace settings::when {

  namespace {

    std::tm local(std::time_t time) {
      std::tm day{};
      localtime_r(&time, &day);
      return day;
    }

  } // namespace

  std::string day(std::time_t time, std::time_t now) {
    const std::tm day = local(time);
    const auto isDaysAgo = [&](int days) {
      std::tm then = local(now);
      then.tm_mday -= days;
      std::mktime(&then);
      return then.tm_year == day.tm_year && then.tm_yday == day.tm_yday;
    };
    if (isDaysAgo(0)) {
      return i18n::tr("settings.changes.today");
    }
    if (isDaysAgo(1)) {
      return i18n::tr("settings.changes.yesterday");
    }
    const bool thisWeek = now - time < 6 * 24 * 3600;
    std::array<char, 48> text{};
    std::strftime(text.data(), text.size(), thisWeek ? "%A" : "%B", &day);
    return thisWeek ? std::string(text.data()) : std::format("{} {}", day.tm_mday, text.data());
  }

  std::string clock(std::time_t time) {
    const std::tm day = local(time);
    std::array<char, 16> text{};
    std::strftime(text.data(), text.size(), "%H:%M", &day);
    return text.data();
  }

} // namespace settings::when
