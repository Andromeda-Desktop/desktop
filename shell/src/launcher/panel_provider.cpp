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
#include <optional>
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
  // Every switch with a service behind it. Recording is a command: it waits until the launcher is off the screen.
  const std::pair<std::string_view, bool> toggles[]{
      {"wifi", shortcuts.network != nullptr},
      {"bluetooth", shortcuts.bluetooth != nullptr},
      {"hotspot", shortcuts.hotspot != nullptr},
      {"airplane", true},
      {"notification", shortcuts.notifications != nullptr},
      {"dark_mode", shortcuts.theme != nullptr},
      {"nightlight", shortcuts.nightLight != nullptr},
      {"caffeine", shortcuts.idleInhibitor != nullptr},
      {"lid_keep_awake", shortcuts.idleInhibitor != nullptr},
      {"rotation_lock", shortcuts.rotationLock != nullptr},
      {"mic_mute", shortcuts.audio != nullptr},
  };
  for (const auto& [id, present] : toggles) {
    if (!present) {
      continue;
    }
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

std::optional<LauncherResult> PanelProvider::resultById(const std::string& id) const {
  return resultWithId(panels({}, true), id);
}

std::vector<LauncherResult> PanelProvider::panels(std::string_view text, bool prefixed) const {
  if (m_panelManager == nullptr) {
    return {};
  }

  static const std::vector<std::string> kIgnoredPanels{"polkit", "setup-wizard", "test", "launcher"};
  const std::vector<std::string>& ignored = kIgnoredPanels;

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
    addToggles(results, query);
  }
  return results;
}

void PanelProvider::addToggles(std::vector<LauncherResult>& results, const std::string& query) const {
  std::string name = query;
  std::optional<bool> wanted;
  if (const auto space = query.rfind(' '); space != std::string::npos) {
    const std::string last = query.substr(space + 1);
    for (const auto& [on, key] : {std::pair{true, "control-center.quick.on"}, {false, "control-center.quick.off"}}) {
      if (last == (on ? "on" : "off") || last == StringUtils::toLower(i18n::tr(key))) {
        wanted = on;
        name = StringUtils::trim(std::string_view(query).substr(0, space));
      }
    }
  }
  for (const auto& shortcut : m_shortcuts) {
    const auto id = shortcut->id();
    const auto label = id == "notification" ? i18n::tr("control-center.detail.focus.dnd") : shortcut->defaultLabel();
    const auto title = StringUtils::toLower(label);
    // "wifi" is also "Wi-Fi", "dnd" the Focus switch.
    std::string plain = title;
    std::erase_if(plain, [](char c) { return c == '-' || c == ' '; });
    const bool matches = title.contains(name) || plain.contains(name) || id.contains(name)
        || StringUtils::toLower(shortcut->defaultLabel()).contains(name) || (id == "notification" && name == "dnd");
    if (!matches || !shortcut->enabled() || (m_config && !ShortcutRegistry::isAvailable(id, m_config->config()))) {
      continue;
    }
    // A stateful tile (Night Light's schedule, a joined network) names its state as the Control Center tile does.
    auto state = shortcut->displayLabel();
    if (state == shortcut->defaultLabel()) {
      state = i18n::tr("launcher.providers.panel.builtin.control-center");
    }
    const bool whole = title == name || plain == name;
    LauncherResult result{
        .id = "toggle:" + std::string(id),
        .title = label,
        .subtitle = std::move(state),
        .glyphName = shortcut->displayIcon(),
        .presentation = "quick-toggle",
        .score = name.empty() ? 0.0 : whole ? 2000.0 : title.starts_with(name) || plain.starts_with(name) ? 1800.0 : 8.0,
    };
    LauncherControl control{.kind = LauncherControl::Kind::Switch, .on = toggleOn(*shortcut)};
    if (wanted.has_value()) {
      result.title = i18n::tr(*wanted ? "launcher.commands.turn-on" : "launcher.commands.turn-off", "name", label);
      result.score += name.empty() ? 0.0 : 600.0;
      control.typed = true;
      control.value = *wanted ? 1.0 : 0.0;
    }
    result.control = std::move(control);
    results.push_back(std::move(result));
  }
}

Shortcut* PanelProvider::toggleFor(const LauncherResult& result) const {
  const auto it = std::ranges::find_if(m_shortcuts, [&](const auto& shortcut) {
    return result.id == "toggle:" + std::string(shortcut->id());
  });
  return it == m_shortcuts.end() ? nullptr : it->get();
}

bool PanelProvider::toggleOn(const Shortcut& shortcut) const {
  const auto it = m_expected.find(std::string(shortcut.id()));
  if (it == m_expected.end() || it->second == shortcut.active()) {
    if (it != m_expected.end()) {
      m_expected.erase(it);
    }
    return shortcut.active();
  }
  return it->second;
}

std::optional<LauncherControl> PanelProvider::control(const LauncherResult& result) const {
  auto control = result.control;
  if (const Shortcut* shortcut = toggleFor(result); shortcut != nullptr && control.has_value()) {
    control->on = toggleOn(*shortcut);
  }
  return control;
}

bool PanelProvider::setControl(const LauncherResult& result, double value) {
  Shortcut* shortcut = toggleFor(result);
  if (shortcut == nullptr || !shortcut->enabled()) {
    return false;
  }
  if (const bool on = value != 0.0; on != toggleOn(*shortcut)) {
    shortcut->onClick();
    m_expected[std::string(shortcut->id())] = on;
  }
  return true;
}

bool PanelProvider::activate(const LauncherResult& result) {
  if (m_panelManager == nullptr) {
    return false;
  }
  if (!result.providerId.empty() && result.providerId != id()) {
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
  const Shortcut* shortcut = toggleFor(result);
  const bool typed = result.control.has_value() && result.control->typed;
  const bool turnsOn = typed ? result.control->value != 0.0 : shortcut == nullptr || !toggleOn(*shortcut);
  return {
      {.id = "open", .title = i18n::tr(turnsOn ? "launcher.actions.turn-on" : "launcher.actions.turn-off"),
       .glyph = turnsOn ? "toggle-right" : "toggle-left"},
      {.id = "controls", .title = i18n::tr("launcher.pill.open-controls"), .glyph = "adjustments"},
  };
}

LauncherActionOutcome PanelProvider::runAction(const LauncherResult& /*result*/, std::string_view actionId) {
  return actionId == "controls" && activate(LauncherResult{.id = "control-center", .providerId = std::string(id())})
      ? LauncherActionOutcome::Close
      : LauncherActionOutcome::Ignored;
}
