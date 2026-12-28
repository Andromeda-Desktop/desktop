#pragma once

#include "app/service_host.h"
#include "core/signal.h"
#include "core/timer_manager.h"
#include "notification/focus_timer.h"
#include "notification/focus_triggers.h"
#include "notification/notification_settings.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

class ConfigService;
class INetworkService;
class NotificationManager;
class PipeWireService;
class SessionActivityWatch;
class SystemHealthService;

// Focus without the user: the triggers, the filters of the Focus on now, the Do Not Disturb holds (notifications.dnd
// rule, lock screen), the Focus timer and the Focus kept over a restart.
class FocusModule final : public ServiceModule {
public:
  struct Hooks {
    // Each returns null while its service is not there.
    std::function<SessionActivityWatch*()> sessionActivity;
    std::function<PipeWireService*()> pipewire;
    std::function<INetworkService*()> network;
    std::function<SystemHealthService*()> systemHealth;
    std::function<std::optional<std::string>()> fullscreenApp;
    std::function<std::vector<std::string>()> outputs; // connector names
    std::function<bool()> lockShown;
    // Somebody else starts or stops seeing the screen: names leave or come back.
    std::function<void()> screenSharedChanged;
    // What the Focus filters change; an empty value gives the user's own back.
    std::function<void(const std::string& scheme)> liveScheme;
    std::function<void(const std::string& mode)> themeMode;
    std::function<void(const std::string& path)> wallpaper;
    std::function<void(const std::optional<std::vector<std::string>>& names)> bars;
    std::function<void()> badgesChanged;
  };

  FocusModule(ConfigService& config, NotificationManager& notifications, Hooks hooks);
  ~FocusModule() override;

  [[nodiscard]] std::string_view name() const override { return "focus"; }
  [[nodiscard]] bool reads(const ConfigChangeSet& change) const override;
  void start(const Config& config) override;
  void stop() override;
  void reload(const Config& config) override;

  // Takes over the manager's Focus callbacks and brings back the saved Focus.
  void restore();
  // The saved run of the Focus timer; one that ended meanwhile is told now.
  void restoreTimer();
  [[nodiscard]] FocusTimer& timer() noexcept { return m_timer; }

  // Reads the trigger inputs, starts or ends the trigger Focus, and arms the timer for the next schedule edge. Not the
  // filters: a Focus that changes here calls scheduleUpdate().
  void applyTriggers();
  // Triggers and filters on the next loop turn: after startup (the saved Focus is restored before), and after
  // startFocus ends the old Focus first, an interim change that must not read as a dismissal. Also at a schedule edge
  // and after a sleep, which can jump over one.
  void scheduleUpdate();
  void applyRuleDoNotDisturb();
  // lockscreen.dnd: Do Not Disturb while locked, as a Focus started by "lockscreen" that unlock ends.
  void syncLockScreenDoNotDisturb();
  // Ends a timed, trigger or lock-screen Focus. A hold that still wants Do Not Disturb (a held rule, the lock screen
  // while locked) takes over in the same change, so DND never drops in between and the end never reads as the user
  // turning it off.
  void endAutomaticFocus();

private:
  // The notifications.dnd rule hold. Held keeps DND on while the hold lasts, also when a trigger or lock-screen Focus
  // that covered it ends; UserCleared: the user ended DND during the hold, so it stays off until the next hold.
  enum class RuleDnd : std::uint8_t { Off, Held, UserCleared };

  // Applies the [notification.focus.<id>] filters of the Focus on now, or drops them; the user's settings stay.
  void applyFilters();

  ConfigService& m_config;
  NotificationManager& m_notifications;
  Hooks m_hooks;
  RuleDnd m_ruleDnd = RuleDnd::Off;
  std::vector<focus::Trigger> m_triggers;
  focus::TriggerState m_triggerState;
  FocusRules m_appliedFilter;
  // A run that ends hands Do Not Disturb to a hold that still wants it.
  FocusTimer m_timer;
  Signal<>::ScopedConnection m_timerSaved;
  Timer m_updateTimer;
  Timer m_scheduleTimer;
};
