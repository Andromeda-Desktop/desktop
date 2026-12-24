#include "launcher/settings_provider.h"

#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "shell/panel/panel_manager.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_search.h"
#include "util/string_utils.h"

std::string SettingsProvider::displayName() const { return i18n::tr("launcher.browser.actions.settings"); }

std::vector<LauncherResult> launcher::settingsResults(
    const std::vector<settings::SettingEntry>& registry, const Config& config, std::string_view text
) {
  std::vector<LauncherResult> results;
  const auto query = settings::normalizedSettingQuery(text);
  const std::string kind = i18n::tr("launcher.browser.actions.settings");
  for (const auto& page : settings::settingsPages()) {
    if (!page.inSidebar) {
      continue;
    }
    const std::string title = i18n::tr(settings::settingsPageLabelKey(page));
    const auto name = settings::normalizedSettingQuery(title);
    if (name.contains(query) || page.id.contains(query) || page.keywords.contains(query)) {
      const bool exact = name == query || page.id == query;
      const bool prefix = name.starts_with(query) || page.id.starts_with(query);
      results.push_back({
          .id = std::string(page.id),
          .title = title,
          .subtitle = kind + " · " + i18n::tr(settings::settingsPageGroupLabelKey(page.group)),
          .glyphName = std::string(page.glyph),
          .score = exact ? 1700.0 : prefix ? 1550.0 : 5.0,
      });
    }
  }
  if (!query.empty()) {
    for (const auto& hit : settings::matchSettings(registry, config, text)) {
      if (results.size() >= 50) {
        break;
      }
      const auto& page = settings::settingsPageForEntry(*hit.entry);
      results.push_back({
          .id = "entry:" + settings::settingEntryKey(*hit.entry),
          .title = hit.entry->title,
          .subtitle = kind + " · " + i18n::tr(settings::settingsPageLabelKey(page)),
          .glyphName = std::string(page.glyph),
          .score = hit.rank == 0 ? 1600.0 : hit.rank == 1 ? 1300.0 : 5.0 - hit.rank,
      });
    }
  }
  return results;
}

std::vector<LauncherResult> SettingsProvider::query(std::string_view text) const {
  if (m_registry.empty() && !text.empty()) {
    m_registry = settings::buildSettingsRegistry(m_config.config(), nullptr, nullptr,
                                                 m_environment ? m_environment() : settings::RegistryEnvironment{});
  }
  return launcher::settingsResults(m_registry, m_config.config(), StringUtils::trim(text));
}

bool SettingsProvider::activate(const LauncherResult& result) {
  // The launcher closes before the deferred open runs, so the token for an open window is minted from the pick now.
  m_panels.openWindowFromInput(true, m_panels.settingsWindowOpen(), [panels = &m_panels, target = result.id](std::string token) {
    DeferredCall::callLater([panels, target, token = std::move(token)] {
      panels->openSettingsWindow(target, false, token);
    });
  });
  return true;
}
