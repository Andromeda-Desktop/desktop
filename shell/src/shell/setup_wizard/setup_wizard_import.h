#pragma once

#include "shell/settings/settings_modal_host.h"
#include "shell/settings/settings_registry.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class ConfigService;
class Node;
class Renderer;
class SettingsControl;

namespace settings {
  class SetupController;
}

namespace setup {
  class Folder;
  class Steps;
}

// The first start's "Bring your setup": the import sheet of Settings > Your Setup, shown over the wizard.
class SetupWizardImport {
public:
  struct Host {
    ConfigService* config = nullptr;
    std::function<float()> scale;
    // The compositor's settings while they are bound; the sheet names its rows.
    std::function<const SettingsControl*()> compositor;
    // An import switched the setup.
    std::function<void()> switched;
    setup::Folder* folder = nullptr;
    setup::Steps* steps = nullptr;
  };

  explicit SetupWizardImport(Host host);
  ~SetupWizardImport();
  SetupWizardImport(const SetupWizardImport&) = delete;
  SetupWizardImport& operator=(const SetupWizardImport&) = delete;

  // The wizard is built: the setup in use now is the one an import changes. It stays until finished().
  void opened();
  void finished();
  // Another setup is in use than when the wizard opened.
  [[nodiscard]] bool imported() const;

  // Asks for a setup file, or for a setup folder, and shows what it would change.
  void choose(bool folder);

  // The sheet goes into `root`, over `content`, which leaves the Tab order while it shows.
  void layout(Node& root, Node& content, Renderer& renderer, float width, float height);
  void update(Renderer& renderer);
  // The scene is about to go.
  void close();
  void stepsChanged();
  [[nodiscard]] bool sheetOpen() const;
  // Escape while the sheet is open.
  void escape(std::uint32_t sym, std::uint32_t modifiers);

private:
  Host m_host;
  // Before m_controller: its sheet lives in these modals.
  settings::SettingsModalHost m_modals;
  std::unique_ptr<settings::SetupController> m_controller;
  std::vector<settings::SettingEntry> m_registry;
  std::optional<std::filesystem::path> m_before;
  Node* m_root = nullptr;
  Renderer* m_renderer = nullptr;
};
