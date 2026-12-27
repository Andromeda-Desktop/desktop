#pragma once

#include "app/service_host.h"
#include "hooks/hook_manager.h"

// The user's [hooks] commands and hook directories.
class HooksModule final : public ServiceModule {
public:
  struct Hooks {
    HookManager::CommandRunner run;
    HookManager::CommandRunner runBlocking;
  };

  explicit HooksModule(Hooks hooks);

  [[nodiscard]] std::string_view name() const override { return "hooks"; }
  [[nodiscard]] bool reads(const ConfigChangeSet& change) const override;
  void start(const Config& config) override;
  void reload(const Config& config) override;

  [[nodiscard]] HookManager& service() noexcept { return m_service; }

private:
  Hooks m_hooks;
  HookManager m_service;
};
