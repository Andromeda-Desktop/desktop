#pragma once

#include "launcher/launcher_provider.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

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
  [[nodiscard]] std::vector<LauncherAction> actions(const LauncherResult& result) const override;
  LauncherActionOutcome runAction(const LauncherResult& result, std::string_view actionId) override;
  [[nodiscard]] bool isLoading() const override { return m_loading; }
  [[nodiscard]] std::optional<std::string> answeredQuery() const override { return m_answered; }

private:
  void clearQuery() const;
  [[nodiscard]] std::vector<LauncherResult> evaluate(std::string_view text) const;

  ClipboardService* m_clipboard;
  CalculatorService& m_calculator;
  std::function<void()> m_resultsChanged;
  // The broker matches answers to the text it asked, so the raw text is the key; the engine gets it trimmed.
  mutable std::string m_asked;
  mutable std::optional<std::string> m_answered;
  mutable bool m_loading = false;
  mutable std::string m_expression;
  mutable std::vector<LauncherResult> m_results;
  mutable std::uint64_t m_sequence = 0;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
