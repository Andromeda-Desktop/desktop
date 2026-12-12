#pragma once

#include "launcher/launcher_provider.h"

#include <memory>

class ClipboardService;
class CalculatorService;

class MathProvider : public LauncherProvider {
public:
  MathProvider(ClipboardService* clipboard, CalculatorService& calculator);

  [[nodiscard]] std::string_view defaultPrefix() const override { return "calc"; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }
  [[nodiscard]] std::string_view id() const override { return "Calculator"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "calculator"; }
  [[nodiscard]] bool supportsGrid() const override { return false; }
  [[nodiscard]] bool supportsAutoPaste() const override { return true; }

  void onLauncherOpened() override;
  void setResultsChangedCallback(std::function<void()> callback) override { m_resultsChanged = std::move(callback); }
  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  [[nodiscard]] std::vector<LauncherResult> queryPrefixed(std::string_view text) const override;
  bool activate(const LauncherResult& result) override;

private:
  void clearQuery() const;
  [[nodiscard]] std::vector<LauncherResult> evaluate(std::string_view text) const;

  ClipboardService* m_clipboard;
  CalculatorService& m_calculator;
  std::function<void()> m_resultsChanged;
  mutable std::string m_expression;
  mutable std::vector<LauncherResult> m_results;
  mutable std::uint64_t m_sequence = 0;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
