#pragma once

#include <functional>
#include <memory>
#include <string>

class ConfigService;
class DirectoryWatcher;
class FileWatcher;
class LinkService;
class LogindService;
class NotificationManager;
class PanelManager;
class SettingsWindow;
class SetupWizardPanel;
class ShellWaylandConnection;
class SoftwareUpdateService;
class SystemBus;
namespace setup {
  class Folder;
  class KeepPrompt;
  class Steps;
}

// The first start, and a whole desktop taken from a file: the wizard, "Keep this setup?", the kept folder and the steps
// that follow.
class SetupFeature {
public:
  struct Services {
    ConfigService& config;
    PanelManager& panels;
    SettingsWindow& settingsWindow;
    ShellWaylandConnection& wayland;
    DirectoryWatcher& folders;
    FileWatcher& files;
    NotificationManager& notifications;
    // What the bus may not offer: null then.
    std::function<SystemBus*()> systemBus;
    std::function<LinkService*()> link;
    std::function<LogindService*()> logind;
    std::function<SoftwareUpdateService*()> updates; // makes it when it is first asked for
    std::function<void(const std::string&)> copy;    // to the clipboard
    std::function<bool()> passwordAsked;
  };

  explicit SetupFeature(Services services);
  ~SetupFeature();
  SetupFeature(const SetupFeature&) = delete;
  SetupFeature& operator=(const SetupFeature&) = delete;

  void registerPanels();
  // Once the services are up, before anything can open a panel.
  void start();
  // The first start is not finished: the wizard opens on its own.
  [[nodiscard]] bool isFirstRun() const;
  void openOnFirstRun();

  // The settings files changed, also when no value did.
  void settingsChanged();
  void updatesChanged();
  // A password prompt takes the wizard's place; the wizard comes back when no prompt or other panel is open.
  void promptOpens();
  void comeBack();

private:
  void startSteps();
  [[nodiscard]] std::unique_ptr<SetupWizardPanel> makeWizard();

  Services m_services;
  std::unique_ptr<setup::KeepPrompt> m_keep;
  std::unique_ptr<setup::Folder> m_folder;
  std::unique_ptr<setup::Steps> m_steps;
  SetupWizardPanel* m_wizard = nullptr; // the panel manager owns it; null until first opened
  // Last member: calls queued with it drop first.
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
