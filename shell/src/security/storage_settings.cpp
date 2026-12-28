#include "security/storage_settings.h"

#include "config/config_types.h"
#include "security/storage_settings_schema.h"
#include "util/string_utils.h"

#include <filesystem>
#include <string>
#include <string_view>

using namespace andromeda::config::schema;

const StorageConfig& storageSettings(const Config& config) { return config.features.get<StorageConfig>(); }

const Schema<StorageConfig>& storageSettingsSchema() {
  static const Schema<StorageConfig> s = {
      custom<StorageConfig>(
          "key_source",
          [](const toml::table& table, StorageConfig& out, std::string_view parentPath, Diagnostics& diag) {
            const auto value = table["key_source"].value<std::string>();
            if (!value.has_value()) {
              warnWrongType(table, "key_source", parentPath, diag, "a string");
              return;
            }
            const std::string source = StringUtils::trim(*value);
            if (source == "secret-service") {
              out.keySource = StorageKeySource::SecretService;
            } else if (source == "file") {
              out.keySource = StorageKeySource::File;
            } else {
              diag.error(joinPath(parentPath, "key_source"), R"(key_source must be "secret-service" or "file")");
            }
          },
          [](toml::table& table, const StorageConfig& in) {
            table.insert_or_assign("key_source", in.keySource == StorageKeySource::File ? "file" : "secret-service");
          }
      ),
      pathStringField(&StorageConfig::keyFile, "key_file"),
      finalize<StorageConfig>([](StorageConfig& out, std::string_view parentPath, Diagnostics& diag) {
        if (out.keySource == StorageKeySource::File) {
          if (out.keyFile.empty()) {
            diag.error(joinPath(parentPath, "key_file"), R"(storage with key_source = "file" requires key_file)");
          } else if (!std::filesystem::path(out.keyFile).is_absolute()) {
            diag.error(joinPath(parentPath, "key_file"), "key_file must resolve to an absolute path");
          }
        } else if (!out.keyFile.empty()) {
          diag.error(joinPath(parentPath, "key_file"), R"(key_file requires key_source = "file")");
        }
      }),
  };
  return s;
}

const andromeda::config::FeatureSettings& storageFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<StorageConfig>(
      andromeda::config::RootPlace::BeforeStore, "storage", storageSettingsSchema()
  );
  return feature;
}
