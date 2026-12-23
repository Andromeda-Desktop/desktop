#pragma once

#include "launcher/launcher_provider.h"

class ConfigService;
class SessionActionRunner;

class SessionProvider : public LauncherProvider {
public:
  SessionProvider(ConfigService* config, SessionActionRunner* actionRunner);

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
  SessionActionRunner* m_actionRunner = nullptr;
};
