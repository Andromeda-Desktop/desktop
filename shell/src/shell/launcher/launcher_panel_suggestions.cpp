#include "launcher/provider_roles.h"
#include "shell/launcher/launcher_panel.h"
#include "shell/launcher/launcher_panel_detail.h"
#include "ui/controls/input.h"

// What Down and Up do on the empty search field (rulebook 9.14): Down lists what the user pinned, what they used last
// and their last search; Up brings that search back. Usage tracking off leaves only the pins.

using namespace launcher_detail;

bool LauncherPanel::tracksUsage() const {
  return m_config == nullptr || launcherSettings(m_config->config()).trackUsage;
}

std::vector<LauncherResult> LauncherPanel::suggestions() {
  // The rows seen without scrolling, the last search among them.
  constexpr std::size_t kRows = 8;
  std::vector<LauncherResult> out;
  const auto add = [&](const std::string& providerId, const std::string& id, bool forget) {
    const LauncherProvider* provider = providerOf({.providerId = providerId});
    auto result = provider == nullptr ? std::nullopt : provider->resultById(id);
    if (!result.has_value() || std::ranges::any_of(out, [&](const LauncherResult& r) {
          return r.providerId == providerId && r.id == result->id;
        })) {
      return;
    }
    result->providerId = providerId;
    result->suggested = forget;
    out.push_back(std::move(*result));
  };
  if (m_config != nullptr) {
    const auto& launcher = launcherSettings(m_config->config());
    for (const DesktopEntry& entry : shell::dock::pinned_apps::resolveEntries(launcher.pinned)) {
      add(std::string(kApplicationsProviderId), entry.path, false);
    }
    for (const std::string& favorite : launcher.favorites) {
      if (const std::size_t colon = favorite.find(':'); colon != std::string::npos) {
        add(favorite.substr(0, colon), favorite.substr(colon + 1), false);
      }
    }
  }
  if (!tracksUsage()) {
    return out;
  }
  const auto& searches = m_usageTracker.searches();
  const std::size_t recentRows = kRows - (searches.empty() ? 0 : 1);
  for (const UsageTracker::Use& use : m_usageTracker.recent()) {
    if (out.size() >= recentRows) {
      break;
    }
    add(use.providerId, use.resultId, true);
  }
  if (!searches.empty()) {
    out.push_back({.id = searches.front(),
                   .providerId = std::string(kPastSearchProviderId),
                   .title = searches.front(),
                   .subtitle = i18n::tr("launcher.suggestions.last-search"),
                   .glyphName = "history",
                   .suggested = true});
  }
  return out;
}

bool LauncherPanel::openSuggestions() {
  if (!m_browserMode || !m_query.empty() || !m_scopedProviderId.empty() || !m_view.is<launcher_view::Default>()) {
    return false;
  }
  m_view.set(launcher_view::Suggestions{});
  onInputChanged({});
  if (m_results.empty()) {
    closeSuggestions();
    return false;
  }
  return true;
}

void LauncherPanel::closeSuggestions() {
  m_view.set(launcher_view::Default{});
  onInputChanged({});
}

bool LauncherPanel::recallSearch() {
  const bool again = !m_recalled.empty() && typedSearch() == m_recalled;
  const bool plain = m_view.is<launcher_view::Default>() && m_query.empty();
  if (!m_browserMode || !tracksUsage() || !m_scopedProviderId.empty() || (!plain && !again)) {
    return false;
  }
  const auto& searches = m_usageTracker.searches();
  const std::size_t index = again ? m_recallIndex + 1 : 0;
  if (index >= searches.size()) {
    return again;
  }
  m_recallIndex = index;
  m_recalled = searches[index];
  setQuery(m_recalled);
  // Typing starts a new search, an arrow edits this one.
  m_ui.input->selectAll();
  return true;
}

void LauncherPanel::rememberSearch() {
  if (tracksUsage() && m_resultProviderId.empty() && m_scopedProviderId.empty() && modeProviderId().empty()
      && !filesScope()) {
    m_usageTracker.recordSearch(StringUtils::trim(typedSearch()));
  }
}

bool LauncherPanel::forgetSuggestion(const LauncherResult& result) {
  if (result.providerId == kPastSearchProviderId) {
    m_usageTracker.forgetSearch(result.id);
  } else {
    m_usageTracker.forget(result.providerId, result.id);
  }
  reapplyCurrentQuery();
  if (m_results.empty()) {
    closeSuggestions();
  }
  return true;
}

std::string LauncherPanel::typedSearch() const {
  return m_view.quicklink().empty() ? m_query : std::string(m_view.quicklink()) + " " + m_query;
}

bool LauncherPanel::enterQuicklink(const std::string& text) {
  if (!m_browserMode || m_ui.input == nullptr || !m_scopedProviderId.empty() || !m_view.is<launcher_view::Default>()) {
    return false;
  }
  const auto* links =
      dynamic_cast<const LauncherQuicklinkRole*>(providerOf({.providerId = std::string(LauncherQuicklinkRole::kId)}));
  auto split = links == nullptr ? std::nullopt : links->splitValue(text);
  if (!split.has_value()) {
    return false;
  }
  m_view.set(launcher_view::Quicklink{.name = std::move(split->first)});
  m_ui.input->setValue(split->second);
  syncFieldToken();
  onInputChanged(split->second);
  return true;
}

void LauncherPanel::leaveQuicklink(const std::string& text) {
  m_view.set(launcher_view::Default{});
  syncFieldToken();
  if (m_ui.input != nullptr) {
    m_ui.input->setValue(text);
  }
  onInputChanged(text);
}

void LauncherPanel::syncFieldToken() {
  if (m_ui.filesToken == nullptr || m_ui.filesTokenLabel == nullptr) {
    return;
  }
  const std::string_view name = m_view.quicklink();
  const bool shown = filesScope() || !name.empty();
  if (!name.empty()) {
    const auto* links =
      dynamic_cast<const LauncherQuicklinkRole*>(providerOf({.providerId = std::string(LauncherQuicklinkRole::kId)}));
    m_ui.filesTokenLabel->setText(links != nullptr ? links->site(name) : std::string(name));
  } else if (filesScope() && m_kindIndex == 0) {
    m_ui.filesTokenLabel->setText(i18n::tr("launcher.files.title"));
  }
  m_ui.filesToken->setVisible(shown);
  m_ui.filesToken->setParticipatesInLayout(shown);
}
