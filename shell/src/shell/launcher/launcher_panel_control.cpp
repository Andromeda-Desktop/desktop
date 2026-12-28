#include "shell/launcher/launcher_adapters.h"
#include "shell/launcher/launcher_panel.h"
#include "shell/launcher/launcher_panel_detail.h"
#include "ui/controls/virtual_grid_view.h"
#include "ui/controls/virtual_list_view.h"

#include <xkbcommon/xkbcommon-keysyms.h>

// A result that carries a switch, a level or a choice changes in its row and the launcher stays open (rulebook 9.14).

LauncherListStyle LauncherPanel::rowStyle() const {
  LauncherListStyle style =
      launcherListStyleFrom(m_browserMode, usesStartLayout(), m_config, contentScale());
  style.behind = m_actions.open;
  style.controls = &m_rowControls;
  return style;
}

LauncherProvider* LauncherPanel::providerOf(const LauncherResult& result) const {
  const auto it =
      std::ranges::find(m_providers, std::string_view(result.providerId), [](const auto& p) { return p->id(); });
  return it == m_providers.end() ? nullptr : it->get();
}

bool LauncherPanel::isAdjusting(const LauncherResult& result) const {
  return m_adjusting.has_value() && m_adjusting->id == result.id && m_adjusting->providerId == result.providerId;
}

void LauncherPanel::syncControl(std::size_t index) {
  LauncherResult& result = m_results[index];
  if (const LauncherProvider* provider = providerOf(result); provider != nullptr) {
    result.control = provider->control(result);
  }
  if (result.control.has_value()) {
    result.control->adjusting = isAdjusting(result);
  }
  if (m_ui.grid != nullptr) {
    m_ui.grid->notifyDataChanged();
  }
  if (m_ui.launcherSections != nullptr) {
    m_ui.launcherSections->notifyDataChanged();
  }
  syncSearchHint();
}

bool LauncherPanel::moveControl(std::size_t index, double value) {
  if (index >= m_results.size()) {
    return false;
  }
  LauncherProvider* provider = providerOf(m_results[index]);
  if (provider == nullptr || !provider->setControl(m_results[index], value)) {
    return false;
  }
  syncControl(index);
  return true;
}

void LauncherPanel::settleControl(std::size_t index) {
  if (LauncherProvider* provider = index < m_results.size() ? providerOf(m_results[index]) : nullptr) {
    provider->endControl(m_results[index], true);
    selectResult(index, false);
  }
}

void LauncherPanel::activateControl(std::size_t index) {
  const LauncherControl control = *m_results[index].control;
  const auto used = [this, providerId = m_results[index].providerId, id = m_results[index].id] {
    rememberSearch();
    if (const LauncherProvider* provider = providerOf({.providerId = providerId});
        provider != nullptr && provider->trackUsage() && tracksUsage()) {
      const auto kept = provider->resultById(id);
      m_usageTracker.record(providerId, kept.has_value() ? kept->id : id);
    }
  };
  switch (control.kind) {
  case LauncherControl::Kind::Switch:
    if (moveControl(index, control.typed ? control.value : control.on ? 0.0 : 1.0)) {
      used();
      if (control.closes) {
        PanelManager::instance().closePanel(false);
      }
    }
    return;
  case LauncherControl::Kind::Level:
    if (control.typed) {
      if (moveControl(index, control.value)) {
        used();
      }
      return;
    }
    if (isAdjusting(m_results[index])) {
      endAdjusting(true);
      return;
    }
    endAdjusting(true);
    m_adjusting = m_results[index];
    syncControl(index);
    return;
  case LauncherControl::Kind::Progress:
    (void)openSelectedActions();
    return;
  case LauncherControl::Kind::Choice:
    if (!m_browserMode) {
      (void)openSelectedActions();
      return;
    }
    openActionsPane(index);
    if (m_actions.open && !m_actions.root.empty() && !m_actions.root.front().children.empty()) {
      const LauncherAction choices = m_actions.root.front();
      m_actions.choices = true;
      showActions(choices.title, choices.children);
    }
    return;
  }
}

void LauncherPanel::endAdjusting(bool keep) {
  if (!m_adjusting.has_value()) {
    return;
  }
  const LauncherResult result = *std::exchange(m_adjusting, std::nullopt);
  if (LauncherProvider* provider = providerOf(result); provider != nullptr) {
    provider->endControl(result, keep);
  }
  const auto it = std::ranges::find_if(m_results, [&](const LauncherResult& r) {
    return r.id == result.id && r.providerId == result.providerId;
  });
  if (it != m_results.end()) {
    syncControl(static_cast<std::size_t>(it - m_results.begin()));
  } else {
    syncSearchHint();
  }
}

bool LauncherPanel::handleAdjustingKey(std::uint32_t sym, std::uint32_t modifiers) {
  if (m_selectedIndex >= m_results.size() || !isAdjusting(m_results[m_selectedIndex])
      || !m_results[m_selectedIndex].control.has_value()) {
    endAdjusting(true);
    return false;
  }
  if (KeybindMatcher::matches(KeybindAction::Validate, sym, modifiers)) {
    endAdjusting(true);
    return true;
  }
  if (KeybindMatcher::matches(KeybindAction::Cancel, sym, modifiers)) {
    endAdjusting(false);
    return true;
  }
  const std::uint32_t plain = modifiers & ~KeyMod::Shift;
  const bool left = KeybindMatcher::matches(KeybindAction::Left, sym, plain);
  if (left || KeybindMatcher::matches(KeybindAction::Right, sym, plain)) {
    // Shift moves ten steps.
    const LauncherControl control = *m_results[m_selectedIndex].control;
    const double step = control.step * ((modifiers & KeyMod::Shift) != 0 ? 10.0 : 1.0);
    const bool less = left != Style::rtl();
    const double next = std::clamp(control.value + (less ? -step : step), control.minValue, control.maxValue);
    if (next != control.value) {
      (void)moveControl(m_selectedIndex, next);
    }
    return true;
  }
  // A lone modifier starts a chord; every other key keeps the level and does what it always does.
  if (sym < XKB_KEY_Shift_L || sym > XKB_KEY_Hyper_R) {
    endAdjusting(true);
  }
  return false;
}
