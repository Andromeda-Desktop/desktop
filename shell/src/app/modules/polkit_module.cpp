#include "app/modules/polkit_module.h"

#include "auth/sign_in_settings.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/polkit/polkit_agent.h"
#include "dbus/polkit/polkit_poll_source.h"
#include "dbus/polkit/polkit_session_support.h"
#include "dbus/system_bus.h"
#include "shell/polkit/askpass_broker.h"

#include <chrono>
#include <utility>

namespace {
  constexpr Logger kLog("app");
} // namespace

PolkitModule::PolkitModule(
    ConfigService& config, const std::unique_ptr<SystemBus>& systemBus, AskpassBroker& askpass, Hooks hooks
)
    : m_config(config), m_systemBus(systemBus), m_askpass(askpass), m_hooks(std::move(hooks)) {}

PolkitModule::~PolkitModule() = default;

void PolkitModule::start(const Config& /*config*/) { syncAgent(); }

bool PolkitModule::canBeginAskpass() const noexcept {
  // A polkit request without a prompt yet is not in the dialog state, so ask the agent too.
  return m_dialog.canBeginAskpass() && (m_agent == nullptr || !m_agent->hasPendingRequest());
}

bool PolkitModule::active() const noexcept {
  return signInSettings(m_config.config()).polkitAgent && m_agent != nullptr && m_agent->registered();
}

void PolkitModule::handle(AuthDialogEvent event) {
  const AuthDialogActions actions = m_dialog.handle(event);
  if (actions.clearInput) {
    m_hooks.clearInput();
  }
  if ((actions.cancelAskpass || actions.refuseAskpass) && m_askpass.hasPendingRequest()) {
    m_askpass.cancelRequest();
  }
  if (actions.cancelPolkit && m_agent != nullptr && m_agent->hasPendingRequest()) {
    m_agent->cancelRequest();
  }
  if (actions.armIdleTimer) {
    m_idleCloseTimer.start(std::chrono::milliseconds(150), [this] { handle(AuthDialogEvent::IdleTimer); });
  }
  if (actions.syncPanel) {
    DeferredCall::callLaterIfAlive(m_alive, [this] { m_hooks.syncPanel(); });
  }
}

void PolkitModule::dropAgent() {
  m_pollSource.reset();
  m_agent.reset();
  handle(AuthDialogEvent::PolkitAgentRemoved);
}

void PolkitModule::setLocked(bool locked) {
  m_locked = locked;
  if (m_agent != nullptr) {
    m_agent->setHeld(locked);
  }
}

void PolkitModule::syncAgent() {
  if (m_systemBus == nullptr) {
    dropAgent();
    return;
  }

  if (!signInSettings(m_config.config()).polkitAgent) {
    if (m_agent != nullptr) {
      kLog.info("polkit agent disabled by config");
    }
    dropAgent();
    return;
  }

  if (m_agent != nullptr) {
    return;
  }

  m_agent = std::make_unique<PolkitAgent>(*m_systemBus);
  m_agent->setHeld(m_locked);
  m_agent->setReadyCallback([this](bool ok, const std::string& error) {
    if (!ok) {
      kLog.warn("polkit agent disabled: {}", error);
      DeferredCall::callLaterIfAlive(m_alive, [this, error] {
        if (polkit_session::isNoSessionForPidError(error)) {
          m_hooks.noSession();
        }
        dropAgent();
      });
      return;
    }
    kLog.info("polkit authentication agent active");
  });
  m_agent->setStateCallback([this] {
    if (m_agent == nullptr) {
      return;
    }
    if (!m_agent->hasPendingRequest()) {
      handle(AuthDialogEvent::PolkitEnded);
      return;
    }
    // BeginAuthentication alone has no prompt yet; show-info and request both do.
    const bool hasContent = m_agent->isResponseRequired() || !m_agent->supplementaryMessage().empty();
    handle(hasContent ? AuthDialogEvent::PolkitReady : AuthDialogEvent::PolkitWaiting);
  });
  m_pollSource = std::make_unique<PolkitPollSource>(*m_agent);
  m_agent->start();
}
