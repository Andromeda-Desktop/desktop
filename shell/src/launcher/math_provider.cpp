#include "launcher/math_provider.h"

#include "calculator/calculator_service.h"
#include "clipboard/clipboard_service.h"
#include "i18n/i18n.h"

#include <algorithm>
#include <cctype>

MathProvider::MathProvider(ClipboardService* clipboard, CalculatorService& calculator)
    : m_clipboard(clipboard), m_calculator(calculator) {}

std::string MathProvider::displayName() const { return i18n::tr("launcher.providers.calculator.title"); }

void MathProvider::onLauncherOpened() {
  clearQuery();
  m_answered.reset();
  m_calculator.syncDefinitions();
}

void MathProvider::clearQuery() const {
  if (!m_expression.empty()) {
    ++m_sequence;
    m_expression.clear();
    m_results.clear();
    m_calculator.cancel(desk_calc::Consumer::Launcher);
  }
  m_loading = false;
}

std::vector<LauncherResult> MathProvider::query(std::string_view text) const {
  if (!std::ranges::any_of(text, [](char c) { return c >= '0' && c <= '9'; })) {
    clearQuery();
    m_answered = std::string(text);
    return {};
  }
  return evaluate(text);
}

std::vector<LauncherResult> MathProvider::queryPrefixed(std::string_view text) const { return evaluate(text); }

std::vector<LauncherResult> MathProvider::evaluate(std::string_view text) const {
  m_asked = std::string(text);
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
    text.remove_prefix(1);
  }
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
    text.remove_suffix(1);
  }
  if (text.empty()) {
    clearQuery();
    m_answered = m_asked;
    return {};
  }
  if (text == m_expression) {
    if (!m_loading) {
      m_answered = m_asked;
    }
    return m_results;
  }

  m_expression = text;
  m_results.clear();
  m_loading = true;
  auto sequence = ++m_sequence;
  m_calculator.submit(desk_calc::Consumer::Launcher, {.expression = m_expression, .sequence = sequence},
      [this, sequence, alive = std::weak_ptr<int>(m_alive)](desk_calc::Result result) {
        if (alive.expired() || sequence != m_sequence) {
          return;
        }
        m_loading = false;
        m_answered = m_asked;
        if (result.status == desk_calc::Status::Success && result.value != m_expression
            && result.value != result.normalizedExpression) {
          m_results.push_back({
              .id = "math", .title = "= " + result.display, .subtitle = m_expression, .glyphName = "calculator",
              .presentation = "answer", .score = 10000,
          });
        }
        if (m_resultsChanged) {
          m_resultsChanged();
        }
      });
  return {};
}

bool MathProvider::activate(const LauncherResult& result) {
  return result.id == "math" && m_clipboard != nullptr && m_clipboard->copyText(result.title.substr(2));
}

std::vector<LauncherAction> MathProvider::actions(const LauncherResult& /*result*/) const {
  return {
      {.id = "open", .title = i18n::tr("launcher.actions.copy-answer"), .glyph = "copy", .key = LauncherActionKey::Copy},
      {.id = "copy-all", .title = i18n::tr("launcher.actions.copy-calculation"), .glyph = "calculator"},
  };
}

LauncherActionOutcome MathProvider::runAction(const LauncherResult& result, std::string_view actionId) {
  // The subtitle is the calculation as typed, the title "= answer".
  return actionId == "copy-all" && m_clipboard != nullptr && m_clipboard->copyText(result.subtitle + " " + result.title)
      ? LauncherActionOutcome::Paste
      : LauncherActionOutcome::Ignored;
}
