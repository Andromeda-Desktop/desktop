#include "app_catalog/app_identity.h"
#include "clipboard/clipboard_service.h"
#include "i18n/i18n.h"
#include "render/render_context.h"
#include "shell/settings/agents_model.h"
#include "shell/settings/settings_window.h"
#include "ui/builders.h"
#include "ui/controls/image.h"

#include <ctime>
#include <memory>
#include <string>
#include <utility>

namespace page = settings::agents_page;

void SettingsWindow::setAgents(
    const std::function<std::unique_ptr<AgentsModel>(std::function<void()> changed, std::function<void()> ticked)>& make
) {
  m_agents = make([this] { onAgentsPageChanged(); }, [this] { onAgentAtWorkChanged(); });
}

bool SettingsWindow::agentsShown() const {
  return isOpen() && m_surface->presence() == SurfacePresence::Shown && m_searchQuery.empty() && pageHasPart("agents");
}

void SettingsWindow::onAgentsChanged() {
  if (m_agents != nullptr) {
    m_agents->agentsChanged();
  }
}

void SettingsWindow::onAgentsPageChanged() {
  if (!agentsShown()) {
    return;
  }
  if (m_inputDispatcher.pointerCaptured()) { // a new page would lose the press
    m_agentsRetry.start(std::chrono::milliseconds(100), [this] { onAgentsPageChanged(); });
  } else {
    requestContentRebuild();
  }
}

void SettingsWindow::onAgentAtWorkChanged() {
  if (agentsShown()) {
    m_surface->requestUpdate();
  }
}

void SettingsWindow::updateAgentAtWork(Renderer& renderer) {
  if (!m_agentAtWork.shown.expired()) {
    m_agentAtWork.update(renderer);
  }
}

void SettingsWindow::addAgentsContent(float scale) {
  if (m_buildPart != "agents"
      || m_agents == nullptr
      || m_surface == nullptr
      || (!m_detail.empty() && !page::owns(m_detail))) {
    return;
  }
  m_agents->show(page::sessionOf(m_detail));
  Renderer& renderer = m_surface->renderTarget().renderer();
  m_agentAtWork = settings::addSettingsAgents(
      *m_contentContainer,
      {
          .scale = scale,
          .model = m_agents.get(),
          .detail = m_detail,
          .now = std::time(nullptr),
          .stopChord = shownChord([](const std::string& action) { return action == "agent-stop"; }),
          .openShortcuts = [this] { navigateTo("shortcuts"); },
          .openDetail = [this](std::string detail) { openDetail(std::move(detail)); },
          .appName =
              [entries = desktopEntriesSnapshot()](const std::string& app) {
                const auto entry = app_identity::findDesktopEntry(app, *entries);
                return entry ? entry->name : app;
              },
          .picture =
              [&renderer](const std::string& file, float width, float height) {
                auto image = ui::image({.fit = ImageFit::Contain, .width = width, .height = height});
                (void)image->load(renderer, file, {.mipmap = true});
                return image;
              },
          .confirmDelete =
              [this](const std::string& session) {
                const bool all = session.empty();
                showDeleteAlert(
                    i18n::tr(all ? "settings.agents-page.delete-all-title" : "settings.agents-page.delete-one-title"),
                    i18n::tr("settings.agents-page.delete-body"), i18n::tr("settings.agents-page.delete"),
                    [this, session] {
                      m_agents->deleteHistory(session, [this, session] {
                        if (!session.empty() && page::sessionOf(m_detail) == session) {
                          leaveDetail();
                        }
                      });
                    }
                );
              },
          .copy =
              [this](const std::string& text) {
                if (m_clipboardService != nullptr) {
                  (void)m_clipboardService->copyText(text);
                }
              },
      }
  );
  updateAgentAtWork(renderer);
}
