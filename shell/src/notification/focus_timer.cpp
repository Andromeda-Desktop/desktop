#include "notification/focus_timer.h"

#include "i18n/i18n.h"
#include "notification/notification_manager.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <format>
#include <optional>

namespace focus_timer {

  namespace {

    using std::chrono::milliseconds;

    struct FromIdle {
      TimePoint now;

      Step operator()(const Start& start) const {
        const TimePoint end = std::chrono::floor<milliseconds>(now) + start.length;
        return {Running{end, start.length}, Quiet{end}};
      }
      Step operator()(const Pause&) const { return {Idle{}, {}}; }
      Step operator()(const Resume&) const { return {Idle{}, {}}; }
      Step operator()(const Reset&) const { return {Idle{}, {}}; }
      Step operator()(const Sync&) const { return {Idle{}, {}}; }
    };

    struct FromRunning {
      const Running& run;
      TimePoint now;

      // What is left of the run, never more than its length.
      [[nodiscard]] milliseconds left() const {
        return std::min<milliseconds>(std::chrono::ceil<milliseconds>(run.end - now), run.length);
      }
      [[nodiscard]] Step finished() const { return {Idle{}, Finish{run.length}}; }

      Step operator()(const Start&) const { return {run, {}}; }
      Step operator()(const Pause&) const {
        return run.end <= now ? finished() : Step{Paused{left(), run.length}, Release{}};
      }
      Step operator()(const Resume&) const { return {run, {}}; }
      Step operator()(const Reset&) const { return {run, {}}; }
      Step operator()(const Sync&) const {
        if (run.end <= now) {
          return finished();
        }
        // A clock set back.
        if (run.end - now > run.length) {
          return {Running{std::chrono::floor<milliseconds>(now) + run.length, run.length}, {}};
        }
        return {run, {}};
      }
    };

    struct FromPaused {
      const Paused& paused;
      TimePoint now;

      Step operator()(const Start&) const { return {paused, {}}; }
      Step operator()(const Pause&) const { return {paused, {}}; }
      Step operator()(const Resume&) const {
        const TimePoint end = std::chrono::floor<milliseconds>(now) + paused.left;
        return {Running{end, paused.length}, Quiet{end}};
      }
      Step operator()(const Reset&) const { return {Idle{}, Release{}}; }
      Step operator()(const Sync&) const { return {paused, {}}; }
    };

    std::optional<std::int64_t> number(std::string_view text) {
      std::int64_t value = 0;
      const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
      if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || value <= 0) {
        return std::nullopt;
      }
      return value;
    }

    // A time past this does not fit the system clock.
    constexpr std::int64_t kMaxEndMs = std::chrono::duration_cast<milliseconds>(TimePoint::max().time_since_epoch()).count();

  } // namespace

  Step transition(const State& state, const Event& event, TimePoint now) {
    struct Visitor {
      const Event& event;
      TimePoint now;

      Step operator()(const Idle&) const { return std::visit(FromIdle{now}, event); }
      Step operator()(const Running& run) const { return std::visit(FromRunning{run, now}, event); }
      Step operator()(const Paused& paused) const { return std::visit(FromPaused{paused, now}, event); }
    };
    return std::visit(Visitor{event, now}, state);
  }

  std::string store(const State& state) {
    struct Visitor {
      std::string operator()(const Idle&) const { return {}; }
      std::string operator()(const Running& run) const {
        const auto end = std::chrono::floor<milliseconds>(run.end.time_since_epoch());
        return std::format("running {} {}", end.count(), run.length.count());
      }
      std::string operator()(const Paused& paused) const {
        return std::format("paused {} {}", paused.left.count(), paused.length.count());
      }
    };
    return std::visit(Visitor{}, state);
  }

  State load(std::string_view saved) {
    const auto first = saved.find(' ');
    const auto second = first == std::string_view::npos ? first : saved.find(' ', first + 1);
    if (second == std::string_view::npos) {
      return Idle{};
    }
    const std::string_view kind = saved.substr(0, first);
    const auto time = number(saved.substr(first + 1, second - first - 1));
    const auto length = number(saved.substr(second + 1));
    if (!time.has_value() || !length.has_value()) {
      return Idle{};
    }
    const std::chrono::seconds span{*length};
    if (span < kMinLength || span > kMaxLength || span % std::chrono::minutes{1} != std::chrono::seconds::zero()) {
      return Idle{};
    }
    if (kind == "running" && *time <= kMaxEndMs) {
      return Running{TimePoint{milliseconds{*time}}, span};
    }
    if (kind == "paused" && milliseconds{*time} <= span) {
      return Paused{milliseconds{*time}, span};
    }
    return Idle{};
  }

} // namespace focus_timer

FocusTimer::FocusTimer(
    NotificationManager& notifications, std::function<void()> endQuiet, std::function<focus_timer::TimePoint()> clock
)
    : m_notifications(notifications), m_endQuiet(std::move(endQuiet)), m_clock(std::move(clock)) {}

void FocusTimer::apply(const focus_timer::Event& event) {
  const focus_timer::Step step = focus_timer::transition(m_state, event, now());
  const bool changed = step.state != m_state;
  m_state = step.state;
  arm();
  perform(step.effect);
  if (changed) {
    m_changed.emit();
  }
}

void FocusTimer::restore(std::string_view saved) {
  m_state = focus_timer::load(saved);
  const focus_timer::Step step = focus_timer::transition(m_state, focus_timer::Sync{}, now());
  m_state = step.state;
  arm();
  perform(step.effect);
  if (focus_timer::store(m_state) != saved) {
    m_changed.emit();
  }
}

void FocusTimer::perform(const focus_timer::Effect& effect) {
  if (const auto* quiet = std::get_if<focus_timer::Quiet>(&effect)) {
    const auto seconds = std::chrono::floor<std::chrono::seconds>(now().time_since_epoch()).count();
    if (m_notifications.focus().current(seconds) == nullptr) {
      (void)m_notifications.startFocus(
          "dnd", std::chrono::ceil<std::chrono::seconds>(quiet->until.time_since_epoch()).count(), "timer"
      );
    }
  } else if (std::holds_alternative<focus_timer::Release>(effect)) {
    releaseQuiet();
  } else if (const auto* finish = std::get_if<focus_timer::Finish>(&effect)) {
    // The quiet ends first, so that the notice is seen.
    releaseQuiet();
    const auto minutes = std::chrono::duration_cast<std::chrono::minutes>(finish->length).count();
    (void)m_notifications.addInternal({
        .appName = kShellNotificationAppName,
        .summary = i18n::tr("notifications.internal.focus-timer-over"),
        .body = i18n::trp("notifications.internal.focus-timer-length", minutes),
        .target = NoticeTarget::Nothing{},
    });
  }
}

void FocusTimer::releaseQuiet() {
  const auto& active = m_notifications.focus().active();
  if (active.has_value() && active->startedBy == "timer") {
    m_endQuiet();
  }
}

void FocusTimer::arm() {
  m_timer.stop();
  const auto* run = std::get_if<focus_timer::Running>(&m_state);
  if (run == nullptr) {
    return;
  }
  const auto delay = std::max(std::chrono::ceil<std::chrono::milliseconds>(run->end - now()), std::chrono::milliseconds{0});
  m_timer.start(delay, [this] {
    apply(focus_timer::Sync{});
    // Woken early, or the clock was moved: wait again.
    arm();
  });
}
