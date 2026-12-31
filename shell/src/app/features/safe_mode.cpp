#include "app/safe_mode.h"

#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "config/config_service.h"
#include "core/log.h"
#include "core/timer_manager.h"
#include "dbus/session_bus.h"
#include "ipc/ipc_service.h"
#include "scripting/plugins_config.h"
#include "shell/lockscreen/lock_screen.h"
#include "shell/panel/panel_manager.h"
#include "shell/safe_mode/safe_mode_panel.h"
#include "system/crash_report.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

  constexpr Logger kLog("safe-mode");
  // The bar stands by then, and the lock process has said whether the session is locked.
  constexpr std::chrono::milliseconds kCardDelay{800};

  class SafeModeFeature final : public shell_features::Feature {
  public:
    explicit SafeModeFeature(ShellServices& services)
        : m_services(services), m_config(services.get<ConfigService>()), m_panels(services.get<PanelManager>()),
          m_ipc(services.get<IpcService>()), m_lockScreen(services.get<LockScreen>()),
          m_restart(services.get<ShellRestart>()) {}

    void registerPanels(PanelManager& panels) override {
      if (!safe_mode::active()) {
        return;
      }
      m_plugins = m_config.savedPlugins();
      panels.registerPanel(
          SafeModePanel::kPanelId,
          std::make_unique<SafeModePanel>(SafeModePanel::Hooks{
              .plugins =
                  [this] {
                    std::vector<SafeModePanel::Plugin> out;
                    for (const std::string& id : m_plugins) {
                      out.push_back({
                          .id = id,
                          .name = safe_mode::pluginName(id),
                          .on = std::ranges::contains(m_config.savedPlugins(), id),
                      });
                    }
                    return out;
                  },
              .setPlugin = [this](const std::string& id, bool on) { scripting::setPluginEnabled(m_config, id, on); },
              .saveReport = [] { crash_report::save(0); },
              .leave = [this] { leave(); },
          })
      );
    }

    void start() override {
      if (!safe_mode::active()) {
        return;
      }
      m_cardTimer.start(kCardDelay, [this] {
        m_cardDue = true;
        showCard();
      });
    }

    void afterUnlock() override { showCard(); }

    void stop() override {
      m_stopped = true;
      m_cardTimer.stop();
    }

  private:
    void showCard() {
      if (m_stopped || !safe_mode::active() || m_cardShown || !m_cardDue || m_lockScreen.isLockHeldOrQueued()) {
        return; // locked: the end of the lock calls it again
      }
      m_cardShown = true;
      (void)m_ipc.execute("panel-open safe-mode by-itself");
    }

    void leave() {
      if (!safe_mode::active()) {
        return;
      }
      kLog.info("leaving safe mode: the shell starts again");
      safe_mode::forget();
      m_panels.closePanelById(SafeModePanel::kPanelId);
      const auto exitForRestart = m_restart.now;
      SessionBus* bus = m_services.find<SessionBus>();
      if (bus == nullptr) {
        exitForRestart();
        return;
      }
      // systemd restarts the unit at once, where a restart after an exit waits longer after each crash.
      auto manager = std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(
          bus->connection(), sdbus::ServiceName{"org.freedesktop.systemd1"},
          sdbus::ObjectPath{"/org/freedesktop/systemd1"}
      ));
      const auto failed = [exitForRestart](const std::optional<sdbus::Error>& error) {
        if (error.has_value()) {
          kLog.info("systemd does not restart this shell ({}); it exits to be started again", error->getMessage());
          exitForRestart();
        }
      };
      manager->callMethodAsync("GetUnitByPID")
          .onInterface("org.freedesktop.systemd1.Manager")
          .withArguments(static_cast<std::uint32_t>(::getpid()))
          .uponReplyInvoke([manager, failed](std::optional<sdbus::Error> error, const sdbus::ObjectPath& path) {
            // Started by hand, the shell belongs to the unit of a terminal or of the session, which must go on.
            if (!error.has_value() && !path.ends_with("/andromeda_2dshell_2eservice")) {
              error = sdbus::Error(sdbus::Error::Name{"org.andromeda.NotAUnit"}, "it is not andromeda-shell.service");
            }
            if (error.has_value()) {
              failed(error);
              return;
            }
            manager->callMethodAsync("RestartUnit")
                .onInterface("org.freedesktop.systemd1.Manager")
                .withArguments(std::string("andromeda-shell.service"), std::string("replace"))
                .uponReplyInvoke([manager, failed](std::optional<sdbus::Error> refused, const sdbus::ObjectPath&) {
                  failed(refused);
                });
          });
    }

    ShellServices& m_services;
    ConfigService& m_config;
    PanelManager& m_panels;
    IpcService& m_ipc;
    LockScreen& m_lockScreen;
    ShellRestart& m_restart;
    Timer m_cardTimer;
    bool m_cardDue = false;
    bool m_cardShown = false;
    bool m_stopped = false;
    std::vector<std::string> m_plugins; // on when safe mode started: what the card lists
  };

} // namespace

namespace shell_features {

  std::unique_ptr<Feature> safe_mode(ShellServices& services) { return std::make_unique<SafeModeFeature>(services); }

} // namespace shell_features
