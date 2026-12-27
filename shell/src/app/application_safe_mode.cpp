#include "app/safe_mode.h"
#include "application.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/session_bus.h"
#include "scripting/plugins_config.h"
#include "shell/safe_mode/safe_mode_panel.h"
#include "system/crash_report.h"

#include <algorithm>
#include <chrono>
#include <sdbus-c++/sdbus-c++.h>
#include <unistd.h>

namespace {
  constexpr Logger kLog("safe-mode");
  // The bar stands by then, and the lock process has said whether the session is locked.
  constexpr std::chrono::milliseconds kCardDelay{800};
} // namespace

void Application::initSafeMode() {
  if (!safe_mode::active()) {
    return;
  }
  m_safeModePlugins = m_configService.savedPlugins();
  m_panelManager.registerPanel(
      SafeModePanel::kPanelId,
      std::make_unique<SafeModePanel>(SafeModePanel::Hooks{
          .plugins =
              [this] {
                std::vector<SafeModePanel::Plugin> out;
                for (const std::string& id : m_safeModePlugins) {
                  out.push_back({
                      .id = id,
                      .name = safe_mode::pluginName(id),
                      .on = std::ranges::contains(m_configService.savedPlugins(), id),
                  });
                }
                return out;
              },
          .setPlugin = [this](const std::string& id, bool on) { scripting::setPluginEnabled(m_configService, id, on); },
          .saveReport = [] { crash_report::save(0); },
          .leave = [this] { leaveSafeMode(); },
      })
  );
  m_safeModeCardTimer.start(kCardDelay, [this] {
    m_safeModeCardDue = true;
    showSafeModeCard();
  });
}

void Application::showSafeModeCard() {
  if (!safe_mode::active() || m_safeModeCardShown || !m_safeModeCardDue || m_lockScreen.isLockHeldOrQueued()) {
    return; // locked: the end of the lock calls it again
  }
  m_safeModeCardShown = true;
  (void)m_ipcService.execute("panel-open safe-mode by-itself");
}

void Application::leaveSafeMode() {
  if (!safe_mode::active()) {
    return;
  }
  kLog.info("leaving safe mode: the shell starts again");
  safe_mode::forget();
  m_panelManager.closePanelById(SafeModePanel::kPanelId);
  const auto exitForRestart = [] {
    // The unit starts the shell again after this code too, only a moment later.
    s_displayLost = true;
    s_shutdownRequested = true;
  };
  if (m_bus == nullptr) {
    exitForRestart();
    return;
  }
  // systemd restarts the unit at once, where a restart after an exit waits longer after each crash.
  auto manager = std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(
      m_bus->connection(), sdbus::ServiceName{"org.freedesktop.systemd1"},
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
