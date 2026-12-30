#include "scripting/plugins_ipc.h"

#include "cli/schema_msg.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "scripting/plugin_ipc.h"
#include "scripting/plugin_manager.h"
#include "scripting/plugins_config.h"
#include "util/string_utils.h"

#include <format>
#include <string>
#include <vector>

namespace scripting {
  namespace {
    std::string list(PluginManager& plugins) {
      std::string out;
      // Local-only: IPC handlers run on the main loop, so the listing must never
      // clone or lazy-fetch; it reflects the last-fetched local catalog.
      for (const auto& s : plugins.list(CatalogAccess::LocalOnly)) {
        const std::string dependencies =
            s.dependencies.empty() ? std::string{} : " requires " + StringUtils::join(s.dependencies, ", ");
        const std::string heldBack = s.heldBack
            ? std::format(" held-back (v{} needs plugin API {})", s.latestVersion, s.latestPluginApiVersion)
            : std::string{};
        out += std::format(
            "{} [{}] {} {}{}{}{}{}\n", s.id, s.source, s.version.empty() ? "-" : s.version,
            s.enabled ? "enabled" : "disabled", s.compatible ? "" : " incompatible", heldBack,
            s.deprecated ? " deprecated" : "", dependencies
        );
      }
      return out.empty() ? "(no plugins)\n" : out;
    }

    std::string source(PluginManager& plugins, const ConfigService& config, const std::vector<std::string>& parts) {
      if (parts.size() < 2) {
        return "error: plugins source <list|add|remove> ...\n";
      }
      const std::string& sub = parts[1];
      if (sub == "list") {
        std::string out;
        for (const auto& s : config.config().features.get<PluginsConfig>().sources) {
          out += std::format("{} {} {}\n", s.name, enumToKey(kPluginSourceKinds, s.kind), s.location);
        }
        return out.empty() ? "(no sources)\n" : out;
      }
      if (sub == "add") {
        if (parts.size() < 5) {
          return "error: plugins source add <name> <git|path> <location>\n";
        }
        const auto kind = enumFromKey(kPluginSourceKinds, parts[3]);
        if (!kind.has_value()) {
          return "error: source kind must be 'git' or 'path'\n";
        }
        if (!isValidPluginSourceName(parts[2])) {
          return "error: source name must use letters, digits, '.', '_' or '-', starting with a letter or digit\n";
        }
        plugins.addSource(PluginSourceConfig{.kind = *kind, .name = parts[2], .location = parts[4]});
        return "ok\n";
      }
      if (sub == "remove") {
        if (parts.size() != 3) {
          return "error: plugins source remove <name>\n";
        }
        if (isDefaultPluginSourceName(parts[2])) {
          return "error: built-in plugin sources cannot be removed from IPC\n";
        }
        plugins.removeSource(parts[2]);
        return "ok\n";
      }
      return "error: unknown plugins source subcommand '" + sub + "'\n";
    }

    std::string manage(PluginManager& plugins, const ConfigService& config, const std::string& args) {
      const auto parts = noctalia::ipc::splitWords(args);
      if (parts.empty()) {
        return "error: plugins <list|enable|disable> [author/plugin]\n";
      }
      const std::string& cmd = parts[0];
      if (cmd == "list") {
        return list(plugins);
      }
      if (cmd == "enable") {
        if (parts.size() != 2) {
          return "error: plugins enable <author/plugin>\n";
        }
        const auto res = plugins.enable(parts[1]);
        if (!res.ok) {
          return "error: " + res.error + "\n";
        }
        return plugins.isEnabling(parts[1]) ? "ok (exporting in background; a plugin that asks for permissions waits for your answer in Settings)\n" : "ok\n";
      }
      if (cmd == "disable") {
        if (parts.size() != 2) {
          return "error: plugins disable <author/plugin>\n";
        }
        plugins.disable(parts[1]);
        return "ok\n";
      }
      if (cmd == "update") {
        if (parts.size() != 2) {
          return "error: plugins update <source-name>\n";
        }
        plugins.update(parts[1]);
        return "ok (updating in background)\n";
      }
      if (cmd == "source") {
        return source(plugins, config, parts);
      }
      return "error: unknown plugins subcommand '" + cmd + "'\n";
    }
  } // namespace

  void registerPluginsIpc(IpcService& ipc, PluginManager& plugins, const ConfigService& config) {
    ipc.bind(noctalia::cli::msg::plugin, [](const std::string& args) {
      return PluginIpcRouter::instance().dispatch(args);
    });
    ipc.bind(
        noctalia::cli::msg::plugins,
        [&plugins, &config](const std::string& args) { return manage(plugins, config, args); },
        IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
    );
  }
} // namespace scripting
