#include "hooks/hook_settings.h"

#include "config/config_types.h"
#include "config/schema/diagnostics.h"
#include "hooks/hook_settings_schema.h"

#include <format>

using namespace andromeda::config::schema;

const HooksConfig& hooksSettings(const Config& config) { return config.features.get<HooksConfig>(); }

std::optional<HookKind> hookKindFromKey(std::string_view key) { return enumFromKey(kHookKinds, key); }

std::string_view hookKindKey(HookKind kind) {
  const std::string_view key = enumToKey(kHookKinds, kind);
  return key.empty() ? "unknown" : key;
}

namespace {

  std::string loadSummary(const Config& config) {
    std::size_t used = 0;
    for (const auto& commands : hooksSettings(config).commands) {
      if (!commands.empty()) {
        ++used;
      }
    }
    return std::format("hooks kinds with commands={}", used);
  }

} // namespace

const Schema<HooksConfig>& hooksSettingsSchema() {
  // One field per HookKind, keyed by its canonical name. A value may be a single
  // command string or an array; empty entries are dropped (matching the legacy
  // setHookCommandsFromNode). Every kind is always emitted, even when empty.
  static const Schema<HooksConfig> s = [] {
    Schema<HooksConfig> fields;
    for (std::size_t i = 0; i < static_cast<std::size_t>(HookKind::Count); ++i) {
      const std::string_view key = hookKindKey(static_cast<HookKind>(i));
      fields.push_back(
          custom<HooksConfig>(
              key,
              [i, key](const toml::table& tbl, HooksConfig& out, std::string_view parentPath, Diagnostics& diag) {
                auto& vec = out.commands[i];
                vec.clear();
                const auto* node = tbl.get(key);
                if (node == nullptr) {
                  return;
                }
                if (const auto* str = node->as_string()) {
                  if (!str->get().empty()) {
                    vec.push_back(str->get());
                  }
                  return;
                }
                if (const auto* arr = node->as_array()) {
                  for (auto& v : readStringArray(*arr, joinPath(parentPath, key), diag)) {
                    if (!v.empty()) {
                      vec.push_back(std::move(v));
                    }
                  }
                } else {
                  warnWrongType(diag, joinPath(parentPath, key), *node, "a string or an array of strings");
                }
              },
              [i, key](toml::table& tbl, const HooksConfig& in) {
                toml::array arr;
                for (const auto& cmd : in.commands[i]) {
                  arr.push_back(cmd);
                }
                tbl.insert_or_assign(key, std::move(arr));
              }
          )
      );
    }
    // Only written when a rule is off, so configs without disabled rules keep their shape.
    fields.push_back(
        custom<HooksConfig>(
            "disabled",
            [](const toml::table& tbl, HooksConfig& out, std::string_view parentPath, Diagnostics& diag) {
              for (auto& vec : out.disabled) {
                vec.clear();
              }
              const auto* node = tbl.get("disabled");
              if (node == nullptr) {
                return;
              }
              const auto* table = node->as_table();
              if (table == nullptr) {
                warnWrongType(diag, joinPath(parentPath, "disabled"), *node, "a table of string arrays");
                return;
              }
              for (std::size_t i = 0; i < static_cast<std::size_t>(HookKind::Count); ++i) {
                const std::string_view key = hookKindKey(static_cast<HookKind>(i));
                if (const auto* arr = table->get_as<toml::array>(key)) {
                  out.disabled[i] = readStringArray(*arr, joinPath(joinPath(parentPath, "disabled"), key), diag);
                }
              }
            },
            [](toml::table& tbl, const HooksConfig& in) {
              toml::table disabled;
              for (std::size_t i = 0; i < static_cast<std::size_t>(HookKind::Count); ++i) {
                if (in.disabled[i].empty()) {
                  continue;
                }
                toml::array arr;
                for (const auto& cmd : in.disabled[i]) {
                  arr.push_back(cmd);
                }
                disabled.insert_or_assign(hookKindKey(static_cast<HookKind>(i)), std::move(arr));
              }
              if (!disabled.empty()) {
                tbl.insert_or_assign("disabled", std::move(disabled));
              }
            }
        )
    );
    return fields;
  }();
  return s;
}

const andromeda::config::FeatureSettings& hooksFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = [] {
    andromeda::config::FeatureSettings declared = andromeda::config::declareSettings<HooksConfig>(
        andromeda::config::RootPlace::AfterStore, "hooks", hooksSettingsSchema()
    );
    declared.loadSummary = loadSummary;
    return declared;
  }();
  return feature;
}
