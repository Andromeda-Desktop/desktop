#pragma once

#include "app/service_host.h"
#include "core/timer_manager.h"
#include "shell/polkit/auth_dialog_state.h"

#include <functional>
#include <memory>
#include <string>

class AskpassBroker;
class ConfigService;
class PolkitAgent;
class PolkitPollSource;
class SystemBus;

// The polkit agent with its poll source, and what the authentication dialog shows for it or for askpass. Start
// registers the agent; syncAgent follows the setting before that too.
class PolkitModule final : public ServiceModule {
public:
  struct Hooks {
    // Wipes the text typed into the dialog.
    std::function<void()> clearInput;
    // Makes the panel match mode(): open, refresh or close it.
    std::function<void()> syncPanel;
    // Registration failed because this process has no logind session.
    std::function<void()> noSession;
  };

  PolkitModule(
      ConfigService& config, const std::unique_ptr<SystemBus>& systemBus, AskpassBroker& askpass, Hooks hooks
  );
  ~PolkitModule() override;

  [[nodiscard]] std::string_view name() const override { return "polkit"; }
  void start(const Config& config) override;

  // Makes the agent and its poll source exist exactly when there is a system bus and the setting is on.
  void syncAgent();
  // No administrator prompt starts behind the lock screen (PolkitAgent::setHeld).
  void setLocked(bool locked);
  // The one way to change what the authentication dialog shows.
  void handle(AuthDialogEvent event);

  [[nodiscard]] PolkitAgent* agent() const noexcept { return m_agent.get(); }
  [[nodiscard]] PolkitPollSource* pollSource() const noexcept { return m_pollSource.get(); }
  [[nodiscard]] AuthDialogMode mode() const noexcept { return m_dialog.mode(); }
  [[nodiscard]] bool canBeginAskpass() const noexcept;
  // The setting is on and the agent is registered.
  [[nodiscard]] bool active() const noexcept;

private:
  void dropAgent();

  ConfigService& m_config;
  const std::unique_ptr<SystemBus>& m_systemBus;
  AskpassBroker& m_askpass;
  Hooks m_hooks;
  AuthDialogState m_dialog;
  bool m_locked = false;
  Timer m_idleCloseTimer;
  std::unique_ptr<PolkitAgent> m_agent;
  std::unique_ptr<PolkitPollSource> m_pollSource; // after the agent it reads
  // Last member: destroyed first, so deferred calls queued with it drop before any service goes.
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
