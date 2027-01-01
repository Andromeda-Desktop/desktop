#include "app/modules/polkit_module.h"
#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "compositors/compositor_platform.h"
#include "compositors/password_layout.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "dbus/network/network_secret_agent.h"
#include "shell/network/vpn_prompt_panel.h"
#include "shell/panel/panel_manager.h"
#include "shell/polkit/askpass_broker.h"
#include "shell/polkit/auth_dialog_state.h"
#include "shell/polkit/polkit_panel.h"

#include <memory>

namespace {

  class PromptsFeature final : public shell_features::Feature {
  public:
    explicit PromptsFeature(ShellServices& services)
        : m_services(services), m_config(services.get<ConfigService>()), m_panels(services.get<PanelManager>()),
          m_polkit(services.get<PolkitModule>()), m_askpass(services.get<AskpassBroker>()),
          m_host(services.get<PromptHost>()), m_passwordLayout(services.get<CompositorPlatform>()) {}

    void registerPanels(PanelManager& panels) override {
      panels.registerPanel("polkit", [this] {
        auto polkitPanel = std::make_unique<PolkitPanel>(
            &m_config, [this] { return m_polkit.agent(); }, &m_askpass, [this] { return m_polkit.mode(); },
            [this](AuthDialogEvent event) {
              if (event == AuthDialogEvent::PanelOpened) {
                m_passwordLayout.use();
              } else if (event == AuthDialogEvent::PanelClosed) {
                m_passwordLayout.restore();
              }
              m_polkit.handle(event);
            }
        );
        m_polkitPanel = polkitPanel.get();
        return polkitPanel;
      });
      panels.registerPanel(VpnPromptPanel::kPanelId, [this] {
        auto vpnPromptPanel = std::make_unique<VpnPromptPanel>(
            [this] { return m_services.find<NetworkSecretAgent>(); },
            [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { syncVpnPrompt(); }); }
        );
        m_vpnPromptPanel = vpnPromptPanel.get();
        return vpnPromptPanel;
      });
    }

    void start() override {
      if (m_polkit.mode() != AuthDialogMode::Closed) {
        syncAuthPrompt();
      } else if (
          const NetworkSecretAgent* agent = m_services.find<NetworkSecretAgent>();
          agent != nullptr && agent->pendingRequest() != nullptr
      ) {
        syncVpnPrompt();
      }
    }

    void clearPromptInput() override {
      if (!m_stopped && m_polkitPanel != nullptr) {
        m_polkitPanel->clearInput();
      }
    }

    void syncAuthPrompt() override {
      if (m_stopped) {
        return;
      }
      const bool open = m_panels.isOpenPanel("polkit") && !m_panels.isClosing();
      if (m_polkit.mode() == AuthDialogMode::Closed) {
        if (open) {
          m_panels.close();
        }
        syncVpnPrompt();
        m_host.screenFree();
      } else if (!open) {
        m_host.open("polkit");
      } else {
        m_panels.refresh();
      }
    }

    void syncVpnPrompt() override {
      if (m_stopped) {
        return;
      }
      NetworkSecretAgent* agent = m_services.find<NetworkSecretAgent>();
      const auto* request = agent != nullptr ? agent->pendingRequest() : nullptr;
      if (m_panels.isOpenPanel(VpnPromptPanel::kPanelId)) {
        // A window asks for one request only. Its close comes back here and opens the next one.
        if (request == nullptr || request->id != m_vpnPromptPanel->shownRequest()) {
          m_panels.close();
        }
      } else if (request != nullptr && m_polkit.mode() == AuthDialogMode::Closed) {
        // An open administrator prompt goes first; syncAuthPrompt comes back here when it closes.
        m_host.open(VpnPromptPanel::kPanelId);
      }
    }

    void stop() override {
      m_stopped = true;
      m_alive.reset();
      m_polkitPanel = nullptr;
      m_vpnPromptPanel = nullptr;
    }

  private:
    ShellServices& m_services;
    ConfigService& m_config;
    PanelManager& m_panels;
    PolkitModule& m_polkit;
    AskpassBroker& m_askpass;
    PromptHost& m_host;
    PasswordLayout<CompositorPlatform> m_passwordLayout;
    // Owned by m_panels, each null until first opened.
    PolkitPanel* m_polkitPanel = nullptr;
    VpnPromptPanel* m_vpnPromptPanel = nullptr;
    bool m_stopped = false;
    // Last member: calls queued with it drop first.
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace

namespace shell_features {

  std::unique_ptr<Feature> prompts(ShellServices& services) { return std::make_unique<PromptsFeature>(services); }

} // namespace shell_features
