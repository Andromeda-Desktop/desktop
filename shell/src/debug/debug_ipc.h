#pragma once

class IpcService;

// `andromeda-shell msg log-level-*` and `debug-threads`.
void registerDebugIpc(IpcService& ipc);
