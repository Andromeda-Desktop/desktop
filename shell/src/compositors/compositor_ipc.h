#pragma once

#include <functional>

class CompositorPlatform;
class IpcService;
class WorkspaceAlertService;

// `andromeda-shell msg overview-toggle`, `show-desktop`, `workspace-*` and `keyboard-layout-cycle`.
void registerCompositorIpc(
    IpcService& ipc, CompositorPlatform& platform, WorkspaceAlertService& alerts, std::function<void()> alertsChanged
);
