#pragma once

#include "app/service_host.h"
#include "system/screen_time_service.h"

#include <functional>

class CompositorPlatform;

// Time per app, from the focused window. Built after the compositor platform.
class ScreenTimeModule final : public ServiceModule {
public:
  ScreenTimeModule(CompositorPlatform& platform, std::function<void()> changed);

  [[nodiscard]] std::string_view name() const override { return "screen-time"; }
  [[nodiscard]] bool reads(const ConfigChangeSet& change) const override;
  void start(const Config& config) override;
  void reload(const Config& config) override;

  [[nodiscard]] ScreenTimeService& service() noexcept { return m_service; }

private:
  CompositorPlatform& m_platform;
  std::function<void()> m_changed;
  ScreenTimeService m_service;
};
