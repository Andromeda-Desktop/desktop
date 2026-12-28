#include "compositors/compositor_ipc.h"

#include "cli/schema_msg.h"
#include "compositors/compositor_platform.h"
#include "compositors/workspace_alert_service.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>

namespace {
  namespace msg = noctalia::cli::msg;

  std::string switchWorkspace(const IpcService& ipc, CompositorPlatform& platform, const std::string& args) {
    const auto parts = noctalia::ipc::splitWords(args);
    if (parts.size() != 1 || (parts[0] != "next" && parts[0] != "prev")) {
      return "error: workspace-switch requires <next|prev>\n";
    }
    // A bar widget gesture targets its own monitor; a keybind targets the focused one.
    wl_output* output = nullptr;
    if (const auto& context = ipc.invocationContext(); context.has_value()) {
      output = context->output;
    }
    if (output == nullptr) {
      output = platform.preferredInteractiveOutput();
    }
    const auto workspaces = platform.workspaces(output);
    if (workspaces.empty()) {
      return "error: no workspaces on the target monitor\n";
    }

    const bool forward = parts[0] == "next";
    const auto active = std::ranges::find(workspaces, true, &Workspace::active);
    std::size_t target = 0;
    if (active == workspaces.end()) {
      target = forward ? 0 : workspaces.size() - 1;
    } else {
      const auto current = static_cast<std::size_t>(std::ranges::distance(workspaces.begin(), active));
      if (current == (forward ? workspaces.size() - 1 : 0)) {
        return "ok\n";
      }
      target = forward ? current + 1 : current - 1;
    }
    platform.activateWorkspace(output, workspaces[target]);
    return "ok\n";
  }

  void registerWorkspaceAlerts(
      IpcService& ipc, const CompositorPlatform& platform, WorkspaceAlertService& alerts,
      const std::function<void()>& changed
  ) {
    ipc.bind(msg::workspaceAlertAdd, [&platform, &alerts, changed](const std::string& args) -> std::string {
      const std::string workspace = StringUtils::trim(args);
      if (workspace.empty()) {
        return "error: workspace-alert-add requires <workspace>\n";
      }
      if (!platform.isKnownWorkspaceAlertKey(workspace)) {
        return "error: unknown workspace '" + workspace + "'\n";
      }
      // Store unconditionally. The overlay only marks inactive rows, so
      // alerting the active workspace simply shows once the user leaves it and
      // auto-clears on return; on per-output compositors this also lets an
      // inactive duplicate alert even when the same workspace is active elsewhere.
      (void)alerts.add(workspace);
      changed();
      return "ok\n";
    });
    ipc.bind(msg::workspaceAlertAddWindow, [&platform, &alerts, changed](const std::string& args) -> std::string {
      const auto parts = noctalia::ipc::splitWords(args);
      if (parts.size() != 1) {
        return "error: workspace-alert-add-window requires <window-id>\n";
      }
      const auto workspace = platform.workspaceAlertKeyForWindow(parts[0]);
      if (!workspace.has_value()) {
        return "error: could not resolve workspace for window id '" + parts[0] + "'\n";
      }
      (void)alerts.add(*workspace);
      changed();
      return "ok\n";
    });
    ipc.bind(msg::workspaceAlertClear, [&alerts, changed](const std::string& args) -> std::string {
      const std::string workspace = StringUtils::trim(args);
      if (workspace.empty()) {
        return "error: workspace-alert-clear requires <workspace>\n";
      }
      (void)alerts.clear(workspace);
      changed();
      return "ok\n";
    });
    ipc.bind(msg::workspaceAlertClearAll, [&alerts, changed](const std::string& args) -> std::string {
      if (!noctalia::ipc::splitWords(args).empty()) {
        return "error: workspace-alert-clear-all takes no arguments\n";
      }
      alerts.clearAll();
      changed();
      return "ok\n";
    });
    ipc.bind(
        msg::workspaceAlertStatus,
        [&alerts](const std::string& args) -> std::string {
          if (!noctalia::ipc::splitWords(args).empty()) {
            return "error: workspace-alert-status takes no arguments\n";
          }
          const auto tokens = alerts.tokens();
          return tokens.empty() ? "(no workspace alerts)\n" : StringUtils::join(tokens, "\n") + "\n";
        },
        IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
    );
  }
} // namespace

void registerCompositorIpc(
    IpcService& ipc, CompositorPlatform& platform, WorkspaceAlertService& alerts, std::function<void()> alertsChanged
) {
  ipc.bind(msg::overviewToggle, [&platform](const std::string&) -> std::string {
    return platform.toggleOverview() ? "ok\n" : "error: the compositor has no overview\n";
  });
  ipc.bind(msg::showDesktop, [&platform](const std::string&) -> std::string {
    return platform.toggleShowDesktop() ? "ok\n" : "error: the compositor has no show desktop\n";
  });
  ipc.bindCycle(msg::workspaceSwitch, [&ipc, &platform](const std::string& args) {
    return switchWorkspace(ipc, platform, args);
  });
  ipc.bindCycle(msg::keyboardLayoutCycle, [&platform](const std::string& args) -> std::string {
    if (!noctalia::ipc::splitWords(args).empty()) {
      return "error: keyboard-layout-cycle takes no arguments\n";
    }
    if (!platform.hasKeyboardLayoutBackend()) {
      return "error: this compositor has no keyboard layout backend\n";
    }
    if (!platform.cycleKeyboardLayout()) {
      return "error: failed to cycle the keyboard layout\n";
    }
    return "ok\n";
  });
  registerWorkspaceAlerts(ipc, platform, alerts, std::move(alertsChanged));
}
