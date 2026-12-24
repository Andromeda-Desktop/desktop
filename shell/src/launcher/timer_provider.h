#pragma once

#include "launcher/launcher_provider.h"

#include <chrono>
#include <string>
#include <string_view>
#include <vector>

class ConfigService;
class CountdownService;

// Timers by typing: "timer 10 tea", "10 min" or "1h 20" starts one, and "timer" lists the ones there are, then the
// usual lengths.
class TimerProvider : public LauncherProvider {
public:
  explicit TimerProvider(CountdownService& timers, const ConfigService& config) : m_timers(timers), m_config(config) {}

  [[nodiscard]] std::string_view defaultPrefix() const override { return "timer"; }
  [[nodiscard]] std::string_view id() const override { return "Timers"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "hourglass"; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }

  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  [[nodiscard]] std::vector<LauncherResult> queryPrefixed(std::string_view text) const override;
  bool activate(const LauncherResult& result) override;
  [[nodiscard]] std::vector<LauncherAction> actions(const LauncherResult& result) const override;
  LauncherActionOutcome runAction(const LauncherResult& result, std::string_view actionId) override;

private:
  [[nodiscard]] std::vector<LauncherResult> list() const;
  [[nodiscard]] LauncherResult newTimer(std::chrono::milliseconds total, const std::string& name, double score) const;

  CountdownService& m_timers;
  const ConfigService& m_config;
};
