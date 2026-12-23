#include "launcher/panel_provider.h"

#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "launcher/panel_catalog.h"
#include "shell/control_center/control_center_panel.h"
#include "shell/panel/panel_manager.h"
#include "util/fuzzy_match.h"
#include "util/string_utils.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

  constexpr std::size_t kMaxResults = 50;
  // Synthetic id prefix for a Control Center tab row ("cc-tab:media"). Never
  // collides with a real panel id: built-ins have no colon and plugin ids are
  // "author/plugin:entry" (a slash always precedes the colon).
  constexpr std::string_view kControlCenterTabPrefix = "cc-tab:";

} // namespace

PanelProvider::PanelProvider(PanelManager* panelManager, ControlCenterPanel* controlCenterPanel, ConfigService* config,
                             ShortcutServices shortcuts)
    : m_panelManager(panelManager), m_controlCenterPanel(controlCenterPanel), m_config(config) {
  for (const auto* id : {"dark_mode", "nightlight", "caffeine", "airplane", "notification"}) {
    if (auto shortcut = ShortcutRegistry::create(id, shortcuts)) {
      m_shortcuts.push_back(std::move(shortcut));
    }
  }
}

std::string PanelProvider::displayName() const { return i18n::tr("launcher.providers.panel.title"); }

std::vector<LauncherResult> PanelProvider::query(std::string_view text) const {
  return panels(text, false);
}

std::vector<LauncherResult> PanelProvider::queryPrefixed(std::string_view text) const {
  return panels(text, true);
}

std::vector<LauncherResult> PanelProvider::panels(std::string_view text, bool prefixed) const {
  if (m_panelManager == nullptr) {
    return {};
  }

  static const std::vector<std::string> kNoIgnored;
  const std::vector<std::string>& ignored =
      m_config != nullptr ? m_config->config().shell.launcher.panels.ignored : kNoIgnored;

  std::vector<std::pair<std::string, panel_catalog::Description>> entries;
  const auto ids = prefixed ? m_panelManager->availablePanelIds() : std::vector<std::string>{};
  entries.reserve(ids.size());
  for (const auto& panelId : ids) {
    if (std::ranges::contains(ignored, panelId)) {
      continue;
    }
    entries.emplace_back(panelId, panel_catalog::describe(panelId));
  }

  if (m_controlCenterPanel != nullptr && !std::ranges::contains(ignored, "control-center")) {
    const std::string controlCenterTitle = i18n::tr("launcher.providers.panel.builtin.control-center");
    for (const auto& tab : m_controlCenterPanel->visibleTabsForLauncher()) {
      entries.emplace_back(
          std::string(kControlCenterTabPrefix) + std::string(tab.key),
          panel_catalog::Description{
              .title = i18n::tr(tab.titleKey), .subtitle = controlCenterTitle, .glyph = std::string(tab.glyph)
          }
      );
    }
  }

  struct ScoredPanel {
    std::string id;
    panel_catalog::Description description;
    double score = 0.0;
  };

  const std::string query = StringUtils::toLower(StringUtils::trim(text));
  std::vector<ScoredPanel> scored;
  scored.reserve(entries.size());
  for (auto& [panelId, description] : entries) {
    double score = 0.0;
    if (!query.empty()) {
      const std::string searchable = StringUtils::toLower(description.title + " " + panelId);
      const auto title = StringUtils::toLower(description.title);
      if (!prefixed && !title.contains(query) && !panelId.substr(kControlCenterTabPrefix.size()).contains(query)) {
        continue;
      }
      score = title == query ? 1500.0 : title.starts_with(query) ? 1200.0 : FuzzyMatch::score(query, searchable);
      if (!FuzzyMatch::isMatch(score)) {
        continue;
      }
    }
    scored.push_back(ScoredPanel{.id = std::move(panelId), .description = std::move(description), .score = score});
  }

  if (query.empty()) {
    std::ranges::sort(scored, [](const auto& a, const auto& b) { return a.description.title < b.description.title; });
  } else {
    std::ranges::sort(scored, [](const auto& a, const auto& b) { return a.score > b.score; });
  }
  if (scored.size() > kMaxResults) {
    scored.resize(kMaxResults);
  }

  std::vector<LauncherResult> results;
  results.reserve(scored.size());
  for (auto& entry : scored) {
    LauncherResult result;
    result.id = std::move(entry.id);
    result.title = std::move(entry.description.title);
    result.subtitle = std::move(entry.description.subtitle);
    result.glyphName = std::move(entry.description.glyph);
    result.score = entry.score;
    results.push_back(std::move(result));
  }
  if (!std::ranges::contains(ignored, "control-center")) {
    for (const auto& shortcut : m_shortcuts) {
      const auto id = shortcut->id();
      const auto name = id == "notification" ? i18n::tr("control-center.detail.focus.dnd") : shortcut->defaultLabel();
      const auto title = StringUtils::toLower(name);
      if ((!title.contains(query) && !id.contains(query) && !StringUtils::toLower(shortcut->defaultLabel()).contains(query))
          || !shortcut->enabled() || (m_config && !ShortcutRegistry::isAvailable(id, m_config->config()))) {
        continue;
      }
      // A stateful tile (Night Light's schedule, a joined network) names its state as the Control Center tile does.
      auto state = shortcut->displayLabel();
      if (state == shortcut->defaultLabel()) {
        state = i18n::tr(shortcut->active() ? "control-center.quick.on" : "control-center.quick.off");
      }
      results.push_back({
          .id = "toggle:" + std::string(id),
          .title = name,
          .subtitle = std::move(state),
          .glyphName = shortcut->displayIcon(),
          .presentation = "quick-toggle",
          .score = title == query ? 2000.0 : title.starts_with(query) ? 1800.0 : 8.0,
      });
    }
  }
  return results;
}

bool PanelProvider::activate(const LauncherResult& result) {
  if (m_panelManager == nullptr) {
    return false;
  }
  if (!result.providerId.empty() && result.providerId != id()) {
    return false;
  }

  if (result.presentation == "quick-toggle") {
    for (auto& shortcut : m_shortcuts) {
      if (result.id == "toggle:" + std::string(shortcut->id()) && shortcut->enabled()) {
        shortcut->onClick();
        if (m_changed) {
          m_changed();
        }
        break;
      }
    }
    return false;
  }

  PanelManager* panelManager = m_panelManager;
  wl_output* output = nullptr;
  std::string sourceBarName;
  if (panelManager->isOpenPanel("launcher")) {
    output = panelManager->attachedPanelOutput();
    sourceBarName = panelManager->attachedSourceBarName();
  }

  std::string panelId = result.id;
  std::string context;
  if (panelId.starts_with(kControlCenterTabPrefix)) {
    context = panelId.substr(kControlCenterTabPrefix.size());
    panelId = "control-center";
  }

  // Preserve the launcher's output and source bar across its close, then defer
  // the toggle so that close cannot immediately undo the selected panel's open.
  // An open app window (Wallpaper) gets its token from the pick now, while the launcher surface is alive, and a pick
  // of it opens it: a toggle would close the focused window the user asked for.
  const bool windowOpen = panelManager->windowPanelOpen(panelId);
  panelManager->openWindowFromInput(
      true, windowOpen,
      [panelManager, windowOpen, panelId = std::move(panelId), context = std::move(context), output,
       sourceBarName = std::move(sourceBarName)](std::string token) {
        DeferredCall::callLater([panelManager, windowOpen, panelId, context, output, sourceBarName,
                                 token = std::move(token)] {
          PanelOpenRequest request{
              .output = output, .context = context, .sourceBarName = sourceBarName, .activationToken = token
          };
          if (windowOpen) {
            panelManager->openPanel(panelId, std::move(request));
          } else {
            panelManager->togglePanel(panelId, std::move(request));
          }
        });
      }
  );
  return true;
}

std::vector<LauncherAction> PanelProvider::actions(const LauncherResult& result) const {
  if (result.presentation != "quick-toggle") {
    return {};
  }
  return {
      {.id = "open", .title = i18n::tr("launcher.pill.toggle"), .glyph = "toggle-right"},
      {.id = "controls", .title = i18n::tr("launcher.pill.open-controls"), .glyph = "adjustments"},
  };
}

LauncherActionOutcome PanelProvider::runAction(const LauncherResult& /*result*/, std::string_view actionId) {
  return actionId == "controls" && activate(LauncherResult{.id = "control-center", .providerId = std::string(id())})
      ? LauncherActionOutcome::Close
      : LauncherActionOutcome::Ignored;
}
