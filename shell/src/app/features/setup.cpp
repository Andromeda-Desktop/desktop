#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "clipboard/clipboard_service.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "notification/notification_manager.h"
#include "shell/panel/panel_manager.h"
#include "shell/settings/settings_window.h"
#include "shell/settings/setup_words.h"
#include "shell/setup/setup_folder.h"
#include "shell/setup/setup_keep_prompt.h"
#include "shell/setup/setup_steps.h"
#include "shell/setup_wizard/setup_wizard_panel.h"
#include "system/display_manager.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

class LinkService;
class LogindService;
class SoftwareUpdateService;
class SystemBus;

namespace {

  constexpr const char* kKeepPanel = "setup-keep";
  constexpr const char* kWizardPanel = "setup-wizard";
  constexpr std::string_view kLoginScreenState = "login_screen"; // state.toml

  // The first start, and a whole desktop taken from a file: the wizard, "Keep this setup?", the kept folder and the
  // steps that follow.
  class SetupFeature final : public shell_features::Feature {
  public:
    explicit SetupFeature(ShellServices& services)
        : m_services(services), m_config(services.get<ConfigService>()), m_panels(services.get<PanelManager>()),
          m_settings(services.get<SettingsWindow>()) {}

    void registerPanels(PanelManager& panels) override;
    void start() override;
    bool opensAtStart() const override { return SetupWizardPanel::isFirstRun(m_config); }

    void softwareUpdatesChanged() override {
      if (m_wizard != nullptr) {
        m_wizard->onSoftwareUpdateChanged();
      }
      if (m_steps != nullptr) {
        m_steps->updatesChanged();
      }
    }

    // The prompt takes the wizard's place; the wizard comes back when no prompt or other panel is open.
    void promptOpens() override {
      if (m_wizard != nullptr && m_panels.isOpenPanel(kWizardPanel) && !m_panels.isClosing()) {
        m_wizard->onPromptShown();
      }
    }
    void screenFree() override {
      if (m_wizard != nullptr) {
        m_wizard->onPromptGone();
      }
    }

  private:
    void startSteps();
    void tellOtherLoginScreen();
    [[nodiscard]] std::unique_ptr<SetupWizardPanel> makeWizard();
    [[nodiscard]] std::function<SoftwareUpdateService*()> updates() {
      return [this] { return m_services.find<SoftwareUpdateService>(); };
    }

    ShellServices& m_services;
    ConfigService& m_config;
    PanelManager& m_panels;
    SettingsWindow& m_settings;
    std::unique_ptr<setup::KeepPrompt> m_keep;
    std::unique_ptr<setup::Folder> m_folder;
    std::unique_ptr<setup::Steps> m_steps;
    SetupWizardPanel* m_wizard = nullptr; // the panel manager owns it; null until first opened
    // Last member: calls queued with it drop first.
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

  void SetupFeature::registerPanels(PanelManager& panels) {
    m_keep = std::make_unique<setup::KeepPrompt>(m_services.get<DirectoryWatcher>(), setup::KeepPrompt::Host{
        .open = [&panels] { panels.openPanel(kKeepPanel, PanelOpenRequest{}); },
        .close = [&panels] { panels.closePanelById(kKeepPanel); },
        .refresh = [&panels] { panels.refreshPanel(kKeepPanel); },
        .isOpen = [&panels] { return panels.isOpenPanel(kKeepPanel); },
        .kept =
            [this](setup::StepList steps) {
              m_steps->kept(std::move(steps));
              m_settings.onSetupAnswered(true);
            },
        .settled =
            [this](bool kept) {
              m_steps->reread();
              m_settings.onSetupAnswered(kept);
            },
        .title = setup::keepTitle,
        .text = setup::keepText,
        .error = setup::errorText,
    });
    panels.registerPanel(kKeepPanel, [this] { return m_keep->makePanel(); }, PanelHosting::Persistent);
    panels.registerPanel(kWizardPanel, [this] { return makeWizard(); });
    m_settings.setOnClosed([this] {
      if (m_wizard != nullptr) {
        m_wizard->onSettingsGone();
      }
    });
  }

  std::unique_ptr<SetupWizardPanel> SetupFeature::makeWizard() {
    auto wizard = std::make_unique<SetupWizardPanel>(
        &m_config, &m_services.get<ShellWaylandConnection>(), m_services.find<LinkService>(),
        m_services.find<SystemBus>(), updates()
    );
    wizard->setSetupFolder(*m_folder);
    wizard->setSetupSteps(*m_steps);
    m_wizard = wizard.get();
    return wizard;
  }

  void SetupFeature::start() {
    m_folder = std::make_unique<setup::Folder>(
        m_services.get<DirectoryWatcher>(), m_services.get<FileWatcher>(), m_services.get<NotificationManager>()
    );
    m_folder->start();
    m_settings.setSetupFolder(*m_folder);
    startSteps();
    // Also when no value changed: an override was written, or an import, undo or restore swapped the setup in use.
    m_config.addReloadCallback(
        kEverySetting,
        [this] {
          m_keep->sync();
          m_folder->settingsChanged();
        },
        "setup"
    );
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (opensAtStart()) {
        m_panels.togglePanel(kWizardPanel);
      } else {
        tellOtherLoginScreen();
      }
      m_keep->sync();
    });
  }

  // The installer leaves a login screen that was there in charge, so ours can wait unnoticed. Said once: after that it
  // is a choice. The wizard says it on a first start.
  void SetupFeature::tellOtherLoginScreen() {
    if (m_config.stateBool(kLoginScreenState, "told").value_or(false) || !display_manager::andromedaStandsBy()) {
      return;
    }
    m_config.setStateBool(kLoginScreenState, "told", true);
    m_services.get<NotificationManager>().addInternal(
        {.appName = i18n::tr("notifications.internal.desktop"),
         .summary = i18n::tr("settings.login-screen.other-in-use"),
         .body = i18n::tr(
             "settings.login-screen.other-in-use-body", "name", display_manager::nameOf(display_manager::activeUnit())
         ),
         .target = NoticeTarget::SettingsPage{"lock-screen"},
         .persistInHistory = true}
    );
  }

  void SetupFeature::startSteps() {
    m_steps = std::make_unique<setup::Steps>(
        setup::Steps::Host{
            .updates = updates(),
            .bus = m_services.find<SystemBus>(),
            .logind = [this] { return m_services.find<LogindService>(); },
            .shown =
                [this] {
                  return m_settings.showsSetupSteps() || (m_wizard != nullptr && m_wizard->showsSetupSteps());
                },
            .changed =
                [this] {
                  m_settings.onSetupStepsChanged();
                  if (m_wizard != nullptr) {
                    m_wizard->onSetupStepsChanged();
                  }
                },
            .copy = [this](const std::string& text) { (void)m_services.get<ClipboardService>().copyText(text); },
            .words = setup::stepsText,
        },
        m_services.get<NotificationManager>()
    );
    m_settings.setSetupSteps(*m_steps);
    m_steps->start();
  }

} // namespace

namespace shell_features {

  std::unique_ptr<Feature> setup(ShellServices& services) { return std::make_unique<SetupFeature>(services); }

} // namespace shell_features
