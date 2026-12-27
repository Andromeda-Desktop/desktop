#pragma once

#include "launcher/launcher_provider.h"

#include <functional>

class ConfigService;
struct SessionAction;

class SessionProvider : public LauncherProvider {
public:
  // What runs a picked action; both are set.
  struct Hooks {
    std::function<void(const SessionAction&)> run;
    std::function<void()> rebootToFirmware;
  };

  SessionProvider(ConfigService* config, Hooks hooks);

  [[nodiscard]] std::string_view defaultPrefix() const override { return "session"; }
  [[nodiscard]] std::string_view id() const override { return "Session"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "power"; }
  [[nodiscard]] bool supportsGrid() const override { return true; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }

  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  [[nodiscard]] std::optional<LauncherResult> resultById(const std::string& id) const override;

  bool activate(const LauncherResult& result) override;
  [[nodiscard]] bool asksAgain(const LauncherResult& result) const override;

private:
  ConfigService* m_config = nullptr;
  Hooks m_hooks;
};
