#pragma once

#include "launcher/app_provider.h"
#include "launcher/session_provider.h"
#include "shell/panel/panel_manager.h"
#include "shell/session/session_action_runner.h"

#include <functional>
#include <string>
#include <utility>

// The argument of each must outlive whatever holds the result.

[[nodiscard]] inline ActivationTokenRequest launcherActivationOf(PanelManager& panels) {
  return [&panels](std::function<void(const std::string&)> done) {
    panels.requestActivationToken("launcher", std::move(done));
  };
}

[[nodiscard]] inline AppProvider::SurfaceContext launcherSurfaceOf(PanelManager& panels) {
  return [&panels] { return panels.popupParentContextForPanel("launcher"); };
}

[[nodiscard]] inline SessionProvider::Hooks sessionHooksOf(SessionActionRunner& runner) {
  return {
      .run =
          [&runner](const SessionAction& action) {
            runner.invoke(action, {}, SessionActionRunner::PowerInteraction::Manual);
          },
      .rebootToFirmware = [&runner] { runner.requestFirmwareReboot(true); },
  };
}
