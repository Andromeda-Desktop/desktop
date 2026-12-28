#pragma once

class ConfigService;
class IpcService;

namespace scripting {
  class PluginManager;

  // `andromeda-shell msg plugin` (to a running plugin) and `plugins` (the installed ones and their sources).
  void registerPluginsIpc(IpcService& ipc, PluginManager& plugins, const ConfigService& config);
} // namespace scripting
