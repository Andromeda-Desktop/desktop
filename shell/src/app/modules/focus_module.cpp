#include "app/modules/focus_module.h"

#include "config/config_service.h"
#include "dbus/andromeda/session_activity_watch.h"
#include "dbus/andromeda/system_health_service.h"
#include "dbus/network/inetwork_service.h"
#include "lockscreen/lockscreen_settings.h"
#include "notification/notification_manager.h"
#include "pipewire/pipewire_service.h"
#include "util/file_utils.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <ctime>
#include <utility>

FocusModule::FocusModule(ConfigService& config, NotificationManager& notifications, Hooks hooks)
    : m_config(config), m_notifications(notifications), m_hooks(std::move(hooks)),
      m_timer(notifications, [this] { endAutomaticFocus(); }) {}

FocusModule::~FocusModule() {
  m_notifications.setFocusExpiredHandler({});
  m_notifications.setFocusChangedCallback({});
}

bool FocusModule::reads(const ConfigChangeSet& change) const { return change.changed<NotificationSettings>(); }

void FocusModule::start(const Config& config) { reload(config); }

void FocusModule::stop() {
  m_updateTimer.stop();
  m_scheduleTimer.stop();
}

void FocusModule::reload(const Config& config) {
  m_notifications.configureFocuses(focus::focusesFromConfig(notificationSettings(config).focusFilters));
  m_triggers = focus::triggersFromConfig(notificationSettings(config).focusTriggers);
  scheduleUpdate();
}

void FocusModule::restore() {
  // The active Focus survives a shell restart (docs/focus.md §3); one whose end time passed meanwhile is dropped. A
  // rule's Focus (Presenting) is not saved: its rule starts it again.
  // A timed Focus that runs out hands Do Not Disturb to a hold that still wants it (rule, lock screen).
  m_notifications.setFocusExpiredHandler([this] { endAutomaticFocus(); });
  m_notifications.setFocusChangedCallback([this] {
    if (m_ruleDnd == RuleDnd::Held && !m_notifications.doNotDisturb()) {
      m_ruleDnd = RuleDnd::UserCleared;
    }
    auto active = m_notifications.focus().active();
    // A rule, trigger or lock-screen Focus comes back from its own source, not from saved state.
    if (active.has_value()
        && (active->startedBy == "rule" || active->startedBy == "lockscreen" || active->startedBy.starts_with("trigger:"))) {
      active.reset();
    }
    (void)m_config.setStateString("focus", "active", active.has_value() ? active->focusId : "");
    (void)m_config.setStateString(
        "focus", "until", active.has_value() && active->untilEpochSec.has_value() ? std::to_string(*active->untilEpochSec) : ""
    );
    (void)m_config.setStateString("focus", "started_by", active.has_value() ? active->startedBy : "");
    (void)m_config.setStateString("focus", "last", m_notifications.lastFocusId());
    scheduleUpdate();
  });
  m_notifications.setLastFocusId(m_config.stateString("focus", "last").value_or("dnd"));
  if (const auto id = m_config.stateString("focus", "active"); id.has_value() && !id->empty()) {
    const std::string until = m_config.stateString("focus", "until").value_or("");
    std::int64_t untilSec = 0;
    const auto parsed = std::from_chars(until.data(), until.data() + until.size(), untilSec);
    // A damaged end time drops the Focus: kept, it would never end.
    if (until.empty() || (parsed.ec == std::errc{} && parsed.ptr == until.data() + until.size())) {
      m_notifications.restoreFocus({
          .focusId = *id,
          .untilEpochSec = until.empty() ? std::nullopt : std::optional(untilSec),
          .startedBy = m_config.stateString("focus", "started_by").value_or("user"),
      });
    }
  }
  m_timerSaved = m_timer.changed().connect([this] {
    (void)m_config.setStateString("focus", "timer", focus_timer::store(m_timer.state()));
  });
}

void FocusModule::restoreTimer() { m_timer.restore(m_config.stateString("focus", "timer").value_or("")); }

void FocusModule::applyTriggers() {
  // The compositor sees every capture (PipeWire, screencopy) and a mirrored output; PipeWire is the fallback
  // without it.
  SessionActivityWatch* activity = m_hooks.sessionActivity();
  const auto presenting = activity != nullptr ? activity->presenting() : std::nullopt;
  PipeWireService* pipewire = m_hooks.pipewire();
  const bool screencast = presenting.has_value() ? *presenting
      : pipewire != nullptr
          && std::ranges::any_of(pipewire->privacyState().captures, [](const PrivacyCapture& capture) {
               return capture.kind == PrivacyCaptureKind::Screen;
             });
  if (m_notifications.screenShared() != screencast) {
    m_notifications.setScreenShared(screencast);
    m_hooks.screenSharedChanged(); // names go before anyone reads them
  }
  m_scheduleTimer.stop();
  if (m_triggers.empty() && !m_triggerState.applied.has_value()) {
    return;
  }
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_r(&now, &local);
  focus::TriggerInputs in{
      .weekday = local.tm_wday,
      .minute = local.tm_hour * 60 + local.tm_min,
      .fullscreenApp = m_hooks.fullscreenApp(),
      .screencast = screencast,
  };
  in.outputs = m_hooks.outputs();
  if (const INetworkService* network = m_hooks.network(); network != nullptr) {
    in.ssid = network->state().ssid;
  }
  const focus::TriggerStep step = focus::arbitrate(
      m_triggerState, focus::wanted(m_triggers, in), m_notifications.focus().active()
  );
  if (step.action == focus::TriggerAction::Start
      && !m_notifications.startFocus(step.match.focusId, std::nullopt, step.match.startedBy)) {
    m_triggerState.applied.reset();
  } else if (step.action == focus::TriggerAction::End) {
    endAutomaticFocus();
  }
  if (const auto minutes = focus::minutesToScheduleChange(m_triggers, in); minutes.has_value()) {
    // The timer does not see a clock that is set, so it looks at the real one at least this often.
    constexpr std::chrono::seconds kLongestWait = std::chrono::minutes(10);
    m_scheduleTimer.start(std::min(std::chrono::seconds(*minutes * 60 - local.tm_sec), kLongestWait), [this] {
      scheduleUpdate();
    });
  }
}

void FocusModule::scheduleUpdate() {
  m_updateTimer.start(std::chrono::milliseconds(0), [this] {
    applyTriggers();
    applyFilters();
  });
}

void FocusModule::applyFilters() {
  const auto active = m_notifications.focus().active();
  const auto& filters = notificationSettings(m_config.config()).focusFilters;
  const auto it = active.has_value() ? std::ranges::find(filters, active->focusId, &FocusRules::name)
                                     : filters.end();
  const FocusRules next = it != filters.end() ? *it : FocusRules{};
  if (next == m_appliedFilter) {
    return;
  }
  m_appliedFilter = next;
  const std::string scheme = next.scheme == "light" || next.scheme == "dark" ? next.scheme : "";
  // The layer first: the publish that the override triggers must not reach the user's scheme.
  m_hooks.liveScheme(scheme);
  m_hooks.themeMode(scheme);
  m_hooks.wallpaper(next.wallpaper.empty() ? "" : FileUtils::expandUserPath(next.wallpaper).string());
  const auto focusBars = next.bars.empty() ? std::nullopt : std::optional(next.bars);
  m_hooks.bars(focusBars);
  m_notifications.setHideHeldBadges(next.hideBadges);
  m_hooks.badgesChanged();
}

// notifications.dnd (the Presenting mode): Do Not Disturb while the hold lasts. It turns off at the end only if the
// rule's own Focus is on.
void FocusModule::applyRuleDoNotDisturb() {
  const SystemHealthService* health = m_hooks.systemHealth();
  const bool hold = health != nullptr && health->knob("notifications.dnd").value_or(0.0) > 0.0;
  if (!hold) {
    const bool wasHeld = m_ruleDnd != RuleDnd::Off;
    m_ruleDnd = RuleDnd::Off;
    const auto& active = m_notifications.focus().active();
    if (wasHeld && active.has_value() && active->startedBy == "rule") {
      m_notifications.endFocus();
    }
    return;
  }
  if (m_ruleDnd != RuleDnd::Off) {
    return;
  }
  m_ruleDnd = RuleDnd::Held;
  m_notifications.setDoNotDisturb(true, "rule");
}

void FocusModule::endAutomaticFocus() {
  if (m_ruleDnd == RuleDnd::Held) {
    (void)m_notifications.startFocus("dnd", std::nullopt, "rule");
  } else if (m_hooks.lockShown() && lockscreenSettings(m_config.config()).dnd) {
    (void)m_notifications.startFocus("dnd", std::nullopt, "lockscreen");
  } else {
    m_notifications.endFocus();
  }
}

void FocusModule::syncLockScreenDoNotDisturb() {
  const auto& active = m_notifications.focus().active();
  if (m_hooks.lockShown() && lockscreenSettings(m_config.config()).dnd) {
    // A Do Not Disturb that is already on stays the user's own, so unlock leaves it on.
    m_notifications.setDoNotDisturb(true, "lockscreen");
  } else if (active.has_value() && active->startedBy == "lockscreen") {
    endAutomaticFocus();
  }
}
