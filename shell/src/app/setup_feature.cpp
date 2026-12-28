#include "app/setup_feature.h"

#include "config/config_service.h"
#include "core/deferred_call.h"
#include "shell/panel/panel_manager.h"
#include "shell/settings/settings_window.h"
#include "shell/settings/setup_words.h"
#include "shell/setup/setup_folder.h"
#include "shell/setup/setup_keep_prompt.h"
#include "shell/setup/setup_steps.h"
#include "shell/setup_wizard/setup_wizard_panel.h"

#include <utility>

namespace {

  constexpr const char* kKeepPanel = "setup-keep";
  constexpr const char* kWizardPanel = "setup-wizard";

} // namespace

SetupFeature::SetupFeature(Services services) : m_services(std::move(services)) {}

SetupFeature::~SetupFeature() = default;

void SetupFeature::registerPanels() {
  PanelManager& panels = m_services.panels;
  m_keep = std::make_unique<setup::KeepPrompt>(m_services.folders, setup::KeepPrompt::Host{
      .open = [&panels] { panels.openPanel(kKeepPanel, PanelOpenRequest{}); },
      .close = [&panels] { panels.closePanelById(kKeepPanel); },
      .refresh = [&panels] { panels.refreshPanel(kKeepPanel); },
      .isOpen = [&panels] { return panels.isOpenPanel(kKeepPanel); },
      .kept =
          [this](setup::StepList steps) {
            m_steps->kept(std::move(steps));
            m_services.settingsWindow.onSetupAnswered(true);
          },
      .settled =
          [this](bool kept) {
            m_steps->reread();
            m_services.settingsWindow.onSetupAnswered(kept);
          },
      .title = setup::keepTitle,
      .text = setup::keepText,
      .error = setup::errorText,
  });
  panels.registerPanel(kKeepPanel, [this] { return m_keep->makePanel(); }, PanelHosting::Persistent);
  panels.registerPanel(kWizardPanel, [this] { return makeWizard(); });
  m_services.settingsWindow.setOnClosed([this] {
    if (m_wizard != nullptr) {
      m_wizard->onSettingsGone();
    }
  });
}

std::unique_ptr<SetupWizardPanel> SetupFeature::makeWizard() {
  auto wizard = std::make_unique<SetupWizardPanel>(
      &m_services.config, &m_services.wayland, m_services.link(), m_services.systemBus(), m_services.updates
  );
  wizard->setSetupFolder(*m_folder);
  wizard->setSetupSteps(*m_steps);
  m_wizard = wizard.get();
  return wizard;
}

void SetupFeature::start() {
  m_folder = std::make_unique<setup::Folder>(m_services.folders, m_services.files, m_services.notifications);
  m_folder->start();
  m_services.settingsWindow.setSetupFolder(*m_folder);
  startSteps();
  DeferredCall::callLaterIfAlive(m_alive, [this] { m_keep->sync(); });
}

void SetupFeature::startSteps() {
  m_steps = std::make_unique<setup::Steps>(
      setup::Steps::Host{
          .updates = m_services.updates,
          .bus = m_services.systemBus(),
          .logind = m_services.logind,
          .shown =
              [this] {
                return m_services.settingsWindow.showsSetupSteps()
                    || (m_wizard != nullptr && m_wizard->showsSetupSteps());
              },
          .changed =
              [this] {
                m_services.settingsWindow.onSetupStepsChanged();
                if (m_wizard != nullptr) {
                  m_wizard->onSetupStepsChanged();
                }
              },
          .copy = m_services.copy,
          .words = setup::stepsText,
      },
      m_services.notifications
  );
  m_services.settingsWindow.setSetupSteps(*m_steps);
  m_steps->start();
}

bool SetupFeature::isFirstRun() const { return SetupWizardPanel::isFirstRun(m_services.config); }

void SetupFeature::openOnFirstRun() {
  if (isFirstRun()) {
    DeferredCall::callLaterIfAlive(m_alive, [this] { m_services.panels.togglePanel(kWizardPanel); });
  }
}

void SetupFeature::settingsChanged() {
  m_keep->sync();
  m_folder->settingsChanged();
}

void SetupFeature::updatesChanged() {
  if (m_wizard != nullptr) {
    m_wizard->onSoftwareUpdateChanged();
  }
  if (m_steps != nullptr) {
    m_steps->updatesChanged();
  }
}

void SetupFeature::promptOpens() {
  if (m_wizard != nullptr && m_services.panels.isOpenPanel(kWizardPanel) && !m_services.panels.isClosing()) {
    m_wizard->onPromptShown();
  }
}

void SetupFeature::comeBack() {
  if (m_wizard != nullptr && !m_services.passwordAsked() && !m_services.panels.isOpen()) {
    m_wizard->onPromptGone();
  }
}
