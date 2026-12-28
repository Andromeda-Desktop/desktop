#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "clipboard/clipboard_service.h"
#include "clipboard/clipboard_settings.h"
#include "compositors/virtual_keyboard_service.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/timer_manager.h"
#include "dbus/file_manager1.h"
#include "dbus/session_bus.h"
#include "launcher/launcher_settings.h"
#include "render/core/async_texture_cache.h"
#include "shell/clipboard/clipboard_panel.h"
#include "shell/clipboard/clipboard_paste.h"
#include "shell/panel/panel_manager.h"

#include <chrono>
#include <filesystem>
#include <string>

namespace {

  class ClipboardFeature final : public shell_features::Feature {
  public:
    explicit ClipboardFeature(ShellServices& services)
        : m_services(services), m_config(services.get<ConfigService>()), m_panels(services.get<PanelManager>()) {}

    void registerPanels(PanelManager& panels) override {
      panels.registerPanel("clipboard", [this] { return makePanel(); });
      // The Spotlight launcher owns clipboard history as a mode (DESIGN.md "Launcher media modes").
      if (launcherSettings(m_config.config()).layout == LauncherLayout::Full) {
        panels.setPanelAlias("clipboard", "launcher", "mode:Clipboard");
      }
    }

    void clipboardChanged() override {
      if (m_panels.isOpenPanel("clipboard")) {
        m_panels.refresh();
      }
    }

  private:
    std::unique_ptr<Panel> makePanel() {
      auto panel = std::make_unique<ClipboardPanel>(
          &m_services.get<ClipboardService>(), &m_config, &m_services.get<AsyncTextureCache>()
      );
      panel->setShowInFilesCallback(
          [this, fileManager = std::make_shared<FileManager1>(m_services.find<SessionBus>())](
              const std::filesystem::path& path
          ) {
            m_panels.requestActivationToken("clipboard", [fileManager, path](const std::string& token) {
              fileManager->showItem(path, token);
            });
          }
      );
      panel->setActivateCallback([this](const ClipboardEntry& entry) { activate(entry); });
      return panel;
    }

    void activate(const ClipboardEntry& entry) {
      if (clipboardSettings(m_config.config()).autoPaste == ClipboardAutoPasteMode::Off) {
        m_panels.close();
        return;
      }
      // Auto-paste injects a keystroke into whatever holds keyboard focus. The animated close keeps
      // the panel surface (and its keyboard focus) alive for the duration of the reveal animation, so
      // the keys would land on the closing panel instead of the target window. Close without animation
      // so focus returns to the toplevel before we paste, mirroring the launcher's app-launch close.
      m_panels.closePanel(false);
      m_paste.start(std::chrono::milliseconds(150), [this, isImage = entry.isImage()] {
        DeferredCall::callLaterIfAlive(m_alive, [this, isImage] {
          (void)clipboard_paste::pasteEntry(
              isImage, clipboardSettings(m_config.config()).autoPaste, m_services.get<VirtualKeyboardService>()
          );
        });
      });
    }

    ShellServices& m_services;
    ConfigService& m_config;
    PanelManager& m_panels;
    Timer m_paste;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace

namespace shell_features {

  std::unique_ptr<shell_features::Feature> clipboard(ShellServices& services) { return std::make_unique<ClipboardFeature>(services); }

} // namespace shell_features
