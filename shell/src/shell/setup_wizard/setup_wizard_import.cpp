#include "shell/setup_wizard/setup_wizard_import.h"

#include "compositors/compositor_detect.h"
#include "compositors/settings_control.h"
#include "config/config_service.h"
#include "platform/input_events.h"
#include "protocols/setup_layer.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "shell/panel/panel_manager.h"
#include "shell/settings/settings_window_setup.h"
#include "wallpaper/wallpaper_choices.h"

#include <utility>

namespace {

  // Where the link to the setup in use points; empty without one.
  std::filesystem::path setupInUse() {
    std::error_code error;
    return std::filesystem::read_symlink(setup_layer::file("shell").parent_path(), error);
  }

} // namespace

SetupWizardImport::SetupWizardImport(Host host) : m_host(std::move(host)) {
  m_modals.initialize(
      PanelManager::instance().inputDispatcher(), [] { PanelManager::instance().requestLayout(); },
      [] { PanelManager::instance().requestUpdateOnly(); }, m_host.scale
  );
  m_controller = std::make_unique<settings::SetupController>(settings::SetupController::Host{
      .modals = &m_modals,
      .scale = m_host.scale,
      .renderer = [this] { return m_renderer; },
      .rebuildPage =
          [this] {
            if (imported()) {
              m_host.switched();
            }
          },
      // There is no Settings page to go to during the first start.
      .openPage = {},
      .dismissSelectDropdown = {},
      .registry = [this]() -> const std::vector<settings::SettingEntry>& { return m_registry; },
      .config = [this]() -> const Config& { return m_host.config->config(); },
      .wallpaper = [this] { return wallpaperChoices(*m_host.config).getDefaultWallpaperPath(); },
      .actions = [this]() -> std::span<const CompositorAction> {
        const SettingsControl* compositor = m_host.compositor();
        if (compositor == nullptr) {
          return {};
        }
        return compositor->actions();
      },
      .folder = m_host.folder,
      .steps = m_host.steps,
  });
}

void SetupWizardImport::stepsChanged() { m_controller->stepsChanged(); }

SetupWizardImport::~SetupWizardImport() = default;

void SetupWizardImport::opened() {
  if (!m_before.has_value()) {
    m_before = setupInUse();
  }
}

void SetupWizardImport::finished() { m_before.reset(); }

bool SetupWizardImport::imported() const { return m_before.has_value() && setupInUse() != *m_before; }

void SetupWizardImport::choose(bool folder) {
  settings::RegistryEnvironment environment;
  if (const SettingsControl* compositor = m_host.compositor(); compositor != nullptr && compositor->ready()) {
    environment.compositorSettings = compositor;
  }
  environment.andromedaCompositor = compositors::isAndromeda();
  m_registry = settings::buildSettingsRegistry(m_host.config->config(), nullptr, nullptr, environment);
  m_controller->chooseImportFile(folder);
}

void SetupWizardImport::layout(Node& root, Node& content, Renderer& renderer, float width, float height) {
  m_renderer = &renderer;
  if (m_root != &root) {
    m_root = &root;
    m_modals.attach(root, &content, renderer, width, height);
  } else {
    m_modals.resize(width, height);
  }
}

void SetupWizardImport::update(Renderer& renderer) {
  if (m_modals.isOpen()) {
    m_modals.update(renderer);
  }
}

void SetupWizardImport::close() {
  m_modals.closeAll();
  m_modals.detach();
  m_root = nullptr;
  m_renderer = nullptr;
}

bool SetupWizardImport::sheetOpen() const { return m_modals.isOpen(); }

void SetupWizardImport::escape(std::uint32_t sym, std::uint32_t modifiers) {
  (void)m_modals.onKeyboardEvent({.sym = sym, .modifiers = modifiers, .pressed = true});
}
