#pragma once

#include "app/service_host.h"
#include "core/timer_manager.h"
#include "idle/idle_inhibitor.h"
#include "idle/idle_manager.h"
#include "idle/presence_watch.h"
#include "idle/screen_off_lock.h"

#include <functional>
#include <memory>

class ConfigService;
class SystemBus;
class WaylandConnection;

// What the computer does while nobody uses it: the idle behaviors, what keeps them off, lock-on-leave and
// wake-on-approach from the presence sensor, and the lock after the screens went off. The idle manager and the
// inhibitor exist from construction; start arms the behaviors and the presence watch.
class IdleModule final : public ServiceModule {
public:
  struct Hooks {
    IdleManager::GraceBeginCallback graceBegin;
    IdleManager::GraceEndCallback graceEnd;
    IdleManager::ActionRunner run;
    // Input came back after an idle time.
    std::function<void()> userActive;
    // No input for a second, with nothing that keeps the computer awake.
    std::function<void()> userResting;
    std::function<void(bool)> dim;
    std::function<void()> lock;
    std::function<void()> wake;
    // Every screen has been off for ScreenOffLock::kDelay.
    std::function<void()> screensStayedOff;
  };

  IdleModule(ConfigService& config, WaylandConnection& wayland, const std::unique_ptr<SystemBus>& systemBus, Hooks hooks);
  ~IdleModule() override;

  [[nodiscard]] std::string_view name() const override { return "idle"; }
  void start(const Config& config) override;

  [[nodiscard]] IdleManager& manager() noexcept { return m_manager; }
  [[nodiscard]] IdleInhibitor& inhibitor() noexcept { return m_inhibitor; }

  void applySettings(const Config& config);
  void syncPresenceSettings();
  void presenceLocked(bool locked);
  void presenceScreenOn(bool on);
  // The screens' power as the lock after screen off sees it.
  void screensPowered(bool on);
  void sessionUnlocked();
  [[nodiscard]] bool screensOn() const noexcept { return m_screenOffLock.screenOn(); }

private:
  void applyPresence(const PresenceWatch::Effects& effects);
  void syncPresenceClaim();
  void syncScreenOffLock();

  ConfigService& m_config;
  WaylandConnection& m_wayland;
  const std::unique_ptr<SystemBus>& m_systemBus;
  Hooks m_hooks;
  IdleInhibitor m_inhibitor;
  IdleManager m_manager;
  // The claim exists iff the watch asks for it.
  PresenceWatch m_presenceWatch;
  std::unique_ptr<PresenceService> m_presence;
  Timer m_presenceTimer;
  ScreenOffLock m_screenOffLock;
  Timer m_screenOffLockTimer;
  // Last member: destroyed first, so deferred calls queued with it drop before any service goes.
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
