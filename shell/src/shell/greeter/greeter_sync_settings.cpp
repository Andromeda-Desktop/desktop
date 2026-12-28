#include "shell/greeter/greeter_sync_settings.h"

#include "config/config_types.h"
#include "config/schema/diagnostics.h"
#include "shell/greeter/greeter_sync_settings_schema.h"
#include "util/string_utils.h"

using namespace andromeda::config::schema;

const ShellGreeterSyncConfig& greeterSyncSettings(const Config& config) {
  return config.shell.features.get<ShellGreeterSyncConfig>();
}

const Schema<ShellGreeterSyncConfig>& greeterSyncSettingsSchema() {
  static const Schema<ShellGreeterSyncConfig> s = {
      field(&ShellGreeterSyncConfig::autoSync, "auto_sync"),
      custom<ShellGreeterSyncConfig>(
          "privilege_command",
          [](const toml::table& tbl, ShellGreeterSyncConfig& out, std::string_view parentPath, Diagnostics& diag) {
            if (auto v = tbl["privilege_command"].value<std::string>()) {
              out.privilegeCommand = StringUtils::trim(*v);
            } else {
              warnWrongType(tbl, "privilege_command", parentPath, diag, "a string");
            }
          },
          [](toml::table& tbl, const ShellGreeterSyncConfig& in) {
            if (!in.privilegeCommand.empty()) {
              tbl.insert_or_assign("privilege_command", in.privilegeCommand);
            }
          }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& greeterSyncFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<ShellGreeterSyncConfig>(
      "shell", "greeter_sync", "session", greeterSyncSettingsSchema()
  );
  return feature;
}
