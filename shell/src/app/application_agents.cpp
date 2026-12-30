#include "application.h"
#include "application_internal.h"

#include "agents/agent_link.h"
#include "app/modules/polkit_module.h"
#include "i18n/i18n.h"
#include "shell/agents/agent_access_panel.h"
#include "shell/agents/agent_panel.h"
#include "shell/settings/agents_model.h"

#include <memory>
#include <utility>

// AI agents (system/crates/andromeda-agentd): the question what one may use, and what the clock's pill says while one
// works.
void Application::registerAgentPanels() {
  m_panelManager.registerPanel(AgentAccessPanel::kPanelId, [this] {
    auto panel = std::make_unique<AgentAccessPanel>(AgentAccessPanel::Hooks{
        .list = [this]() -> const agents::List& { return m_agentLink.list(); },
        .allow = [this](const std::string& agent, agents::Scope scope, const std::vector<std::string>& windows,
                        bool remember) { m_agentLink.allow(agent, scope, windows, remember); },
        .refuse = [this](const std::string& agent) { m_agentLink.send(agent, AgentLink::Event::Refuse); },
        .dismiss = [this](const std::string& agent) { m_agentLink.send(agent, AgentLink::Event::Dismiss); },
        .closed = [this] { DeferredCall::callLater([this] { syncAgentQuestion(); }); },
    });
    m_agentAccessPanel = panel.get();
    return panel;
  });
  m_panelManager.registerPanel(AgentPanel::kPanelId, [this] {
    auto panel = std::make_unique<AgentPanel>(AgentPanel::Hooks{
        .list = [this]() -> const agents::List& { return m_agentLink.list(); },
        .pause = [this](const std::string& agent, bool pause) {
          m_agentLink.send(agent, pause ? AgentLink::Event::Pause : AgentLink::Event::Resume);
        },
        .stop = [this](const std::string& agent) { m_agentLink.send(agent, AgentLink::Event::Stop); },
        .pictures = [this](const std::string& agent, int maxPixels, std::function<void(std::string)> got) {
          if (agent.empty()) {
            m_agentLink.unwatch(AgentPanel::kPanelId);
          } else {
            m_agentLink.watch(AgentPanel::kPanelId, agent, maxPixels, std::move(got));
          }
        },
    });
    m_agentPanel = panel.get();
    return panel;
  });
  m_settingsWindow.setAgents([this](std::function<void()> changed, std::function<void()> ticked) {
    static constexpr std::string_view kViewer = "settings";
    return std::make_unique<AgentsModel>(
        AgentsModel::Hooks{
            .list = [this]() -> const agents::List& { return m_agentLink.list(); },
            .pause = [this](const std::string& agent, bool pause) {
              m_agentLink.send(agent, pause ? AgentLink::Event::Pause : AgentLink::Event::Resume);
            },
            .stop = [this](const std::string& agent) { m_agentLink.send(agent, AgentLink::Event::Stop); },
            .watch = [this] {
              m_panelManager.openPanel(AgentPanel::kPanelId, PanelOpenRequest{.context = AgentPanel::kWatchContext});
            },
            .pictures = [this](const std::string& agent, int maxPixels, std::function<void(std::string)> got) {
              if (agent.empty()) {
                m_agentLink.unwatch(kViewer);
              } else {
                m_agentLink.watch(kViewer, agent, maxPixels, std::move(got));
              }
            },
            .ask = [this](const std::string& request, std::function<void(std::string_view)> answered) {
              m_agentLink.ask(request, std::move(answered));
            },
        },
        std::move(changed), std::move(ticked)
    );
  });
}

void Application::onAgentsChanged() {
  syncLiveActivity();
  if (m_agentPanel != nullptr) {
    m_agentPanel->refresh();
  }
  m_settingsWindow.onAgentsChanged();
  syncAgentQuestion();
}

// One question at a time. A password prompt goes first; its close comes back here.
void Application::syncAgentQuestion() {
  const agents::Agent* asking = m_agentLink.list().asking();
  if (m_panelManager.isOpenPanel(AgentAccessPanel::kPanelId)) {
    if (m_panelManager.isClosing()) {
      return;
    }
    if (asking == nullptr || asking->id != m_agentAccessPanel->shownAgent()) {
      m_panelManager.close();
    } else {
      m_panelManager.refresh();
    }
  } else if (asking != nullptr && m_polkitModule->mode() == AuthDialogMode::Closed) {
    openPromptPanel(AgentAccessPanel::kPanelId);
  }
}

std::optional<LiveActivity> Application::agentActivity() {
  const std::vector<const agents::Agent*> active = m_agentLink.list().active();
  if (active.empty()) {
    return std::nullopt;
  }
  const agents::Agent& first = *active.front();
  const bool paused = first.state == agents::State::Paused;
  return LiveActivity{
      .key = "agent",
      .glyph = "pointer-plus",
      .title = active.size() == 1 ? first.name
                                  : i18n::tr("live-activity.agents", "count", active.size()),
      .placeTitle = i18n::tr("live-activity.agent"),
      .actionGlyph = "player-stop",
      .action = [this, id = first.id] { m_agentLink.send(id, AgentLink::Event::Stop); },
      .actionDestructive = true,
      .secondaryGlyph = paused ? "player-play" : "player-pause",
      .secondaryAction = [this, id = first.id, paused] {
        m_agentLink.send(id, paused ? AgentLink::Event::Resume : AgentLink::Event::Pause);
      },
      .open = [this](wl_output* output) {
        m_panelManager.openPanel(AgentPanel::kPanelId, PanelOpenRequest{.output = output});
      },
      .since = first.since,
      .panel = AgentPanel::kPanelId,
      .compact = LiveActivity::Compact::Agent,
  };
}
