#include "app/modules/idle_module.h"

#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/system_bus.h"
#include "idle/idle_settings.h"
#include "lockscreen/lockscreen_settings.h"

#include <exception>
#include <utility>

namespace {
  constexpr Logger kLog("app");
} // namespace

IdleModule::IdleModule(
    ConfigService& config, WaylandConnection& wayland, const std::unique_ptr<SystemBus>& systemBus, Hooks hooks
)
    : m_config(config), m_wayland(wayland), m_systemBus(systemBus), m_hooks(std::move(hooks)) {}

IdleModule::~IdleModule() = default;

void IdleModule::start(const Config& config) {
  m_manager.initialize(m_wayland, m_hooks.graceBegin, m_hooks.graceEnd);
  m_manager.setActionRunner(m_hooks.run);
  m_manager.setLiveIdleChangeCallback([this] {
    if (m_manager.liveIdleSeconds() == 0) {
      m_hooks.userActive();
      applyPresence(m_presenceWatch.activity());
    } else {
      m_hooks.userResting();
    }
  });
  applySettings(config);
  syncPresenceSettings();
}

void IdleModule::applySettings(const Config& config) {
  m_manager.reload(idleSettings(config));
  m_inhibitor.setLidKeepAwake(idleSettings(config).keepAwakeOnLid);
}

void IdleModule::syncPresenceSettings() {
  const auto& idle = idleSettings(m_config.config());
  const bool bus = m_systemBus != nullptr;
  using Leave = PresenceWatch::Leave;
  Leave onLeave = idle.onLeave == "dim" ? Leave::Dim : idle.onLeave == "lock" ? Leave::Lock : Leave::Off;
  if (onLeave == Leave::Lock && !isLockScreenEnabled(m_config.config())) {
    onLeave = Leave::Dim;
  }
  applyPresence(m_presenceWatch.setSettings({
      .onLeave = bus ? onLeave : Leave::Off,
      .wakeOnApproach = bus && idle.wakeOnApproach,
      .leaveDelaySeconds = idle.leaveDelaySeconds,
  }));
}

void IdleModule::presenceLocked(bool locked) { applyPresence(m_presenceWatch.setLocked(locked)); }

void IdleModule::presenceScreenOn(bool on) { applyPresence(m_presenceWatch.setScreenOn(on)); }

void IdleModule::applyPresence(const PresenceWatch::Effects& effects) {
  if (effects.dimChanged) {
    m_hooks.dim(m_presenceWatch.dimmed());
  }
  if (effects.lock && isLockScreenEnabled(m_config.config())) {
    m_hooks.lock();
  }
  if (effects.wake) {
    m_hooks.wake();
  }
  if (effects.rearm) {
    if (const auto delay = m_presenceWatch.timerDelay(); delay.has_value()) {
      m_presenceTimer.start(*delay, [this] { applyPresence(m_presenceWatch.timer(m_manager.liveIdleSeconds())); });
    } else {
      m_presenceTimer.stop();
    }
  }
  // Deferred: a change can come from the client's own D-Bus callback, which must not destroy the client.
  if (m_presenceWatch.claimed() != (m_presence != nullptr)) {
    DeferredCall::callLaterIfAlive(m_alive, [this] { syncPresenceClaim(); });
  }
}

void IdleModule::syncPresenceClaim() {
  if (m_presenceWatch.claimed() == (m_presence != nullptr)) {
    return;
  }
  if (!m_presenceWatch.claimed()) {
    m_presence.reset();
    return;
  }
  try {
    m_presence = std::make_unique<PresenceService>(*m_systemBus, [this](Presence presence) {
      applyPresence(m_presenceWatch.reading(presence));
    });
  } catch (const std::exception& e) {
    kLog.warn("presence sensing disabled: {}", e.what());
  }
}

void IdleModule::screensPowered(bool on) {
  m_screenOffLock.setScreenOn(on);
  syncScreenOffLock();
}

void IdleModule::sessionUnlocked() {
  m_screenOffLock.onUnlocked();
  syncScreenOffLock();
}

void IdleModule::syncScreenOffLock() {
  if (!m_screenOffLock.waiting()) {
    m_screenOffLockTimer.stop();
    return;
  }
  if (m_screenOffLockTimer.active()) {
    return;
  }
  m_screenOffLockTimer.start(ScreenOffLock::kDelay, [this] {
    m_screenOffLock.onDelayElapsed();
    m_hooks.screensStayedOff();
  });
}
