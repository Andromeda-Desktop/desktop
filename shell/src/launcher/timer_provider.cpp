#include "launcher/timer_provider.h"

#include "config/config_service.h"
#include "config/locale_settings.h"
#include "countdown/countdown_service.h"
#include "i18n/i18n.h"
#include "time/time_format.h"

#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <format>
#include <optional>
#include <utility>

namespace {

  using namespace std::chrono_literals;

  constexpr std::string_view kStart = "start:"; // "start:600000:tea"
  constexpr std::string_view kSet = "set:";     // "set:3", a timer that is there
  constexpr auto kUsual = std::to_array<std::chrono::milliseconds>({5min, 10min, 25min});

  // A typed length says what the user wants, more than the same text as a sum (MathProvider's answer has 10000).
  constexpr double kTyped = 12000.0;
  constexpr double kListed = 2500.0;

  template <typename T> std::optional<T> number(std::string_view text) {
    T value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size() && !text.empty() ? std::optional(value) : std::nullopt;
  }

  std::optional<std::uint32_t> timerId(const LauncherResult& result) {
    const std::string_view id = result.id;
    return id.starts_with(kSet) ? number<std::uint32_t>(id.substr(kSet.size())) : std::nullopt;
  }

  std::string word() { return i18n::tr("timer.title"); }

} // namespace

std::string TimerProvider::displayName() const { return i18n::tr("timer.timers"); }

LauncherResult TimerProvider::newTimer(std::chrono::milliseconds total, const std::string& name, double score) const {
  const auto end = std::chrono::ceil<std::chrono::seconds>(m_timers.now().wall + total);
  const std::string length = countdown::lengthText(total);
  return {
      .id = std::format("{}{}:{}", kStart, total.count(), name),
      .title = name.empty() ? i18n::tr("timer.start", "length", length)
                            : i18n::tr("timer.start-named", "length", length, "name", name),
      .subtitle = i18n::tr("timer.ends-at", "time", formatLocalUnixTime(end.count(), localeSettings(m_config.config()).timeFormat)),
      .glyphName = "hourglass",
      .score = score,
  };
}

std::vector<LauncherResult> TimerProvider::list() const {
  std::vector<LauncherResult> out;
  double score = kListed;
  const countdown::Clock now = m_timers.now();
  for (const countdown::Item& timer : m_timers.timers().sorted()) {
    LauncherResult result{
        .id = std::format("{}{}", kSet, timer.id),
        .title = CountdownService::title(timer),
        .glyphName = "hourglass",
        .score = score--,
    };
    switch (timer.state) {
    case countdown::State::Running:
      result.subtitle = i18n::tr("timer.ends-at", "time", m_timers.endText(timer));
      break;
    case countdown::State::Paused:
      result.subtitle = i18n::tr("timer.paused", "left", countdown::clockText(countdown::left(timer, now)));
      break;
    case countdown::State::Done:
      result.subtitle = i18n::tr("timer.ended-at", "time", m_timers.endText(timer));
      break;
    }
    out.push_back(std::move(result));
  }
  for (const auto length : kUsual) {
    out.push_back(newTimer(length, {}, score--));
  }
  return out;
}

std::vector<LauncherResult> TimerProvider::query(std::string_view text) const {
  const std::string name = word();
  if (const auto typed = countdown::typed(text, name); typed.has_value()) {
    return {newTimer(typed->total, typed->name, kTyped)};
  }
  return countdown::asksForTimers(text, name) ? list() : std::vector<LauncherResult>{};
}

std::vector<LauncherResult> TimerProvider::queryPrefixed(std::string_view text) const {
  if (const auto typed = countdown::typed("timer " + std::string(text), word()); typed.has_value()) {
    return {newTimer(typed->total, typed->name, kTyped)};
  }
  return text.find_first_not_of(' ') == std::string_view::npos ? list() : std::vector<LauncherResult>{};
}

bool TimerProvider::activate(const LauncherResult& result) {
  if (const auto id = timerId(result); id.has_value()) {
    return m_timers.pause(*id) || m_timers.resume(*id) || m_timers.stop(*id);
  }
  std::string_view rest = result.id;
  if (!rest.starts_with(kStart)) {
    return false;
  }
  rest.remove_prefix(kStart.size());
  const auto colon = rest.find(':');
  const auto total = number<std::int64_t>(rest.substr(0, colon));
  return colon != std::string_view::npos && total.has_value()
      && m_timers.start(std::chrono::milliseconds(*total), rest.substr(colon + 1)).has_value();
}

std::vector<LauncherAction> TimerProvider::actions(const LauncherResult& result) const {
  const auto id = timerId(result);
  const countdown::Item* timer = id.has_value() ? m_timers.timers().find(*id) : nullptr;
  if (timer == nullptr) {
    return {};
  }
  const LauncherAction more{.id = "more", .title = i18n::tr("timer.one-more"), .glyph = "plus"};
  if (timer->state == countdown::State::Done) {
    return {{.id = "open", .title = i18n::tr("timer.stop"), .glyph = "x"}, more};
  }
  const bool paused = timer->state == countdown::State::Paused;
  return {
      {.id = "open", .title = i18n::tr(paused ? "timer.resume" : "timer.pause"), .glyph = paused ? "player-play" : "player-pause"},
      more,
      {.id = "stop", .title = i18n::tr("timer.stop"), .glyph = "x", .key = LauncherActionKey::Delete},
  };
}

LauncherActionOutcome TimerProvider::runAction(const LauncherResult& result, std::string_view actionId) {
  const auto id = timerId(result);
  if (!id.has_value()) {
    return LauncherActionOutcome::Ignored;
  }
  const bool done = actionId == "more" ? m_timers.add(*id, 1min) : actionId == "stop" && m_timers.stop(*id);
  return done ? LauncherActionOutcome::Refresh : LauncherActionOutcome::Ignored;
}
