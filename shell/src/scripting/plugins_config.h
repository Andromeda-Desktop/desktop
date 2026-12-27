#pragma once

#include "config/enum_option.h"
#include "config/schema/engine.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

class ConfigService;

namespace andromeda::config {
  struct FeatureSettings;
}

// [plugins]: its values, its schema and the writes of it.

// A plugin source: where plugin code comes from. `Git` is a repo URL the host
// caches, updates, and exports plugin runtime files from; `Path` is an
// immutable local directory (e.g. a Nix store path) the host treats read-only
// (update/auto-update/remove are no-ops).
enum class PluginSourceKind : std::uint8_t {
  Git = 0,
  Path = 1,
};

constexpr EnumOption<PluginSourceKind> kPluginSourceKinds[] = {
    {PluginSourceKind::Git, "git", "settings.options.plugins.source.git"},
    {PluginSourceKind::Path, "path", "settings.options.plugins.source.path"},
};

// Background auto-update scope for git plugin sources.
enum class PluginAutoUpdateMode : std::uint8_t {
  None = 0,     // never auto-update
  Official = 1, // only the built-in "official" source
  All = 2,      // every enabled git source
};

constexpr EnumOption<PluginAutoUpdateMode> kPluginAutoUpdateModes[] = {
    {PluginAutoUpdateMode::All, "all", "settings.options.plugins.auto-update.all"},
    {PluginAutoUpdateMode::Official, "official", "settings.options.plugins.auto-update.official"},
    {PluginAutoUpdateMode::None, "none", "settings.options.plugins.auto-update.none"},
};

struct PluginSourceConfig {
  PluginSourceKind kind = PluginSourceKind::Git;
  std::string name;     // stable handle (also the clone subdir for git sources)
  std::string location; // git URL or local path
  bool enabled = true;  // disabled sources are not scanned; their clone is kept
  bool operator==(const PluginSourceConfig&) const = default;
};

// Distribution config: where plugins come from and which are turned on. User
// intent → config (declarative-friendly); clones live under the state dir. A reference ends at the next reload or
// write.
struct PluginsConfig {
  std::vector<PluginSourceConfig> sources;
  std::vector<std::string> enabled; // active plugin ids ("author/plugin"); opt-in for every source
  PluginAutoUpdateMode autoUpdate = PluginAutoUpdateMode::None; // background auto-update scope (startup + every 6h)
  bool operator==(const PluginsConfig&) const = default;
};

// Default sources seeded when [plugins] declares no [[plugins.source]]. Empty: a source runs code on the user's
// machine, so only one that Andromeda controls may ship here.
[[nodiscard]] std::vector<PluginSourceConfig> defaultPluginSources();
[[nodiscard]] bool isDefaultPluginSourceName(std::string_view name);
// Whether the background auto-update mode covers `source` (kind, enabled state, and
// official identity for PluginAutoUpdateMode::Official). The official source matches
// by name AND location, so a user-added source that reuses the name is not the
// official source. Pure, so the auto-update tick and its tests share one decision.
[[nodiscard]] bool sourceInAutoUpdateScope(const PluginSourceConfig& source, PluginAutoUpdateMode mode);
// Source names are stable user-facing handles and git source storage directory names.
// Keep them flat so they can never escape the plugin source cache.
[[nodiscard]] bool isValidPluginSourceName(std::string_view name);

namespace scripting {

  [[nodiscard]] const andromeda::config::schema::Schema<PluginsConfig>& pluginsSchema();
  [[nodiscard]] const andromeda::config::FeatureSettings& pluginsFeature();

  // Add/remove a plugin id ("author/plugin") from the effective [plugins].enabled list. Persists the resulting list to
  // overrides.toml and reloads. No-op if already in that state.
  void setPluginEnabled(ConfigService& config, std::string_view pluginId, bool enabled);
  // Add (replacing any same-named entry) or remove a plugin source in [[plugins.source]], then reload.
  void addPluginSource(ConfigService& config, const PluginSourceConfig& source);
  void removePluginSource(ConfigService& config, std::string_view name);
  // The global [plugins].auto_update mode, which drives background auto-update of git sources.
  void setPluginsAutoUpdate(ConfigService& config, PluginAutoUpdateMode mode);

} // namespace scripting
