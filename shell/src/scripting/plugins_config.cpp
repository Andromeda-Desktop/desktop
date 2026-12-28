#include "scripting/plugins_config.h"

#include "config/config_service.h"
#include "config/feature_settings.h"
#include "config/override_draft.h"
#include "config/safe_layer.h"
#include "protocols/toml.h"
#include "util/plugin_id.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <unordered_set>
#include <utility>

std::vector<PluginSourceConfig> defaultPluginSources() { return {}; }

bool isDefaultPluginSourceName(std::string_view name) {
  const auto sources = defaultPluginSources();
  return std::ranges::contains(sources, name, &PluginSourceConfig::name);
}

bool sourceInAutoUpdateScope(const PluginSourceConfig& source, PluginAutoUpdateMode mode) {
  if (mode == PluginAutoUpdateMode::None || source.kind != PluginSourceKind::Git || !source.enabled) {
    return false;
  }
  if (mode == PluginAutoUpdateMode::All) {
    return true;
  }
  return std::ranges::any_of(defaultPluginSources(), [&source](const PluginSourceConfig& shipped) {
    return shipped.name == "official" && source.name == shipped.name && source.location == shipped.location;
  });
}

bool isValidPluginSourceName(std::string_view name) {
  if (name.empty()) {
    return false;
  }
  const auto first = static_cast<unsigned char>(name.front());
  if (std::isalnum(first) == 0) {
    return false;
  }
  for (const char ch : name) {
    const auto c = static_cast<unsigned char>(ch);
    if (std::isalnum(c) != 0 || ch == '_' || ch == '-' || ch == '.') {
      continue;
    }
    return false;
  }
  return name != "." && name != "..";
}

namespace scripting {
  using namespace andromeda::config::schema;

  namespace {
    const Schema<PluginSourceConfig>& pluginSourceSchema() {
      static const Schema<PluginSourceConfig> s = {
          field(&PluginSourceConfig::name, "name"),
          enumField(&PluginSourceConfig::kind, "kind", kPluginSourceKinds),
          field(&PluginSourceConfig::location, "location"),
          field(&PluginSourceConfig::enabled, "enabled"),
          finalize<PluginSourceConfig>([](PluginSourceConfig& src, std::string_view parentPath, Diagnostics& diag) {
            if (!src.name.empty() && !isValidPluginSourceName(src.name)) {
              diag.warn(
                  joinPath(parentPath, "name"),
                  "invalid plugin source name; use letters, digits, '.', '_' or '-', starting with a letter or digit"
              );
            }
          }),
      };
      return s;
    }
  } // namespace

  const Schema<PluginsConfig>& pluginsSchema() {
    static const Schema<PluginsConfig> s = {
        arrayOf<PluginsConfig, PluginSourceConfig>(
            &PluginsConfig::sources, "source", pluginSourceSchema(),
            [](const PluginSourceConfig& src) { return isValidPluginSourceName(src.name); }
        ),
        field(&PluginsConfig::enabled, "enabled"),
        // auto_update accepts only "all"|"official"|"none"
        custom<PluginsConfig>(
            "auto_update",
            [](const toml::table& tbl, PluginsConfig& out, std::string_view parentPath, Diagnostics& diag) {
              if (auto v = tbl["auto_update"].value<std::string>()) {
                const std::string trimmed = StringUtils::trim(*v);
                if (auto parsed = enumFromKey(kPluginAutoUpdateModes, trimmed)) {
                  out.autoUpdate = *parsed;
                } else {
                  diag.error(
                      joinPath(parentPath, "auto_update"), "unknown value \"" + *v + "\"; expected all|official|none"
                  );
                }
              } else if (tbl.contains("auto_update")) {
                diag.error(joinPath(parentPath, "auto_update"), "expected all|official|none");
              }
            },
            [](toml::table& tbl, const PluginsConfig& in) {
              tbl.insert_or_assign("auto_update", std::string(enumToKey(kPluginAutoUpdateModes, in.autoUpdate)));
            }
        ),
        finalize<PluginsConfig>([](PluginsConfig& plugins, std::string_view parentPath, Diagnostics& diag) {
          for (auto it = plugins.enabled.begin(); it != plugins.enabled.end();) {
            if (scripting::isValidPluginId(*it)) {
              ++it;
              continue;
            }
            diag.warn(joinPath(parentPath, "enabled"), "invalid plugin id \"" + *it + "\"; expected author/plugin");
            it = plugins.enabled.erase(it);
          }
          // Duplicate names would share one checkout on disk: keep the first, error on the rest.
          std::unordered_set<std::string> seen;
          for (auto it = plugins.sources.begin(); it != plugins.sources.end();) {
            if (seen.insert(it->name).second) {
              ++it;
              continue;
            }
            diag.error(
                joinPath(parentPath, "source"),
                "duplicate plugin source name \"" + it->name + "\"; source names must be unique"
            );
            it = plugins.sources.erase(it);
          }
        }),
    };
    return s;
  }

  namespace {

    // The defaults stand also when the section is absent. A schema read can't tell an explicitly empty list from a
    // missing one, so this probes the raw table.
    void seedDefaultSources(PluginsConfig& plugins, const toml::table& root, Diagnostics& /*diag*/) {
      if (root["plugins"]["source"].as_array() == nullptr && plugins.sources.empty()) {
        plugins.sources = defaultPluginSources();
      }
    }

    toml::table pluginsTable(const OverrideDraft& draft) {
      const toml::node* node = draft.find({"plugins"});
      const toml::table* held = node != nullptr ? node->as_table() : nullptr;
      return held != nullptr ? *held : toml::table{};
    }

    toml::table sourceTable(const PluginSourceConfig& source) {
      toml::table entry;
      entry.insert_or_assign("name", source.name);
      entry.insert_or_assign("kind", std::string(enumToKey(kPluginSourceKinds, source.kind)));
      entry.insert_or_assign("location", source.location);
      if (!source.enabled) {
        entry.insert_or_assign("enabled", false);
      }
      return entry;
    }

  } // namespace

  const andromeda::config::FeatureSettings& pluginsFeature() {
    static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<PluginsConfig>(
        andromeda::config::RootPlace::AfterStore, "plugins", pluginsSchema(), seedDefaultSources
    );
    return feature;
  }

  void setPluginEnabled(ConfigService& config, std::string_view pluginId, bool enabled) {
    if (!isValidPluginId(pluginId)) {
      return;
    }
    config.editOverrides(
        [&config, id = std::string(pluginId), enabled](OverrideDraft& draft) {
          std::vector<std::string> next =
              safe_layer::active() ? config.savedPlugins() : config.config().features.get<PluginsConfig>().enabled;
          if (std::ranges::contains(next, id) == enabled) {
            return false;
          }
          if (enabled) {
            next.push_back(id);
          } else {
            std::erase(next, id);
          }
          draft.set({"plugins", "enabled"}, std::move(next));
          return true;
        },
        nullptr
    );
  }

  void addPluginSource(ConfigService& config, const PluginSourceConfig& source) {
    if (!isValidPluginSourceName(source.name)) {
      return;
    }
    config.editOverrides(
        [&config, source](OverrideDraft& draft) {
          toml::table plugins = pluginsTable(draft);
          auto* sources = plugins.get_as<toml::array>("source");
          bool written = false;
          if (sources == nullptr) {
            toml::array seeded;
            for (const auto& existing : config.config().features.get<PluginsConfig>().sources) {
              if (!isValidPluginSourceName(existing.name)) {
                continue;
              }
              seeded.push_back(sourceTable(existing.name == source.name ? source : existing));
              written = written || existing.name == source.name;
            }
            auto [it, _] = plugins.insert_or_assign("source", std::move(seeded));
            sources = it->second.as_array();
          }

          if (!written) {
            // A source name is an identity, not a duplicate key. Replace any existing entry in place: source order is
            // precedence, so toggling enabled must not move the source to the end. Append only a new name.
            bool replaced = false;
            for (auto it = sources->begin(); it != sources->end(); ++it) {
              const auto* tbl = it->as_table();
              const auto name = tbl != nullptr ? (*tbl)["name"].value<std::string>() : std::nullopt;
              if (name && *name == source.name) {
                sources->replace(it, sourceTable(source));
                replaced = true;
                break;
              }
            }
            if (!replaced) {
              sources->push_back(sourceTable(source));
            }
          }
          draft.setTable({"plugins"}, std::move(plugins));
          return true;
        },
        nullptr
    );
  }

  void removePluginSource(ConfigService& config, std::string_view name) {
    config.editOverrides(
        [name = std::string(name)](OverrideDraft& draft) {
          toml::table plugins = pluginsTable(draft);
          auto* sources = plugins.get_as<toml::array>("source");
          if (sources == nullptr) {
            return false;
          }
          bool removed = false;
          for (auto it = sources->begin(); it != sources->end();) {
            const auto* tbl = it->as_table();
            const auto entryName = tbl != nullptr ? (*tbl)["name"].value<std::string>() : std::nullopt;
            if (entryName && *entryName == name) {
              it = sources->erase(it);
              removed = true;
            } else {
              ++it;
            }
          }
          if (!removed) {
            return false;
          }
          draft.setTable({"plugins"}, std::move(plugins));
          return true;
        },
        nullptr
    );
  }

  void setPluginsAutoUpdate(ConfigService& config, PluginAutoUpdateMode mode) {
    config.editOverrides(
        [mode](OverrideDraft& draft) {
          draft.set({"plugins", "auto_update"}, std::string(enumToKey(kPluginAutoUpdateModes, mode)));
          return true;
        },
        nullptr
    );
  }

} // namespace scripting
