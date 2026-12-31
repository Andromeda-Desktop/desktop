#pragma once

#include "protocols/async_file_writer.h"
#include "protocols/toml.h" // IWYU pragma: keep

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace scripting {

  // What a plugin may do outside its own folders (docs/plugin-permissions.md). Default: nothing.
  struct PluginPermissions {
    bool process = false;
    bool network = false;
    bool clipboardRead = false;
    bool environment = false;
    bool calendar = false;
    std::vector<std::string> filesRead;
    std::vector<std::string> filesWrite;

    bool operator==(const PluginPermissions&) const = default;
    // True when every permission in `requested` is also in this set.
    [[nodiscard]] bool covers(const PluginPermissions& requested) const;
    [[nodiscard]] bool empty() const;
  };

  // Reads the manifest's [permissions] table; a missing table means no permissions.
  [[nodiscard]] PluginPermissions parsePluginPermissions(const toml::table& root);

  // What the user allowed each plugin, kept outside the settings (plugin-permissions.toml in the state folder): a plugin
  // that a settings file or an import switches on, or an update that wants more, gets only what is in here.
  // Main thread only.
  class PluginGrants {
  public:
    explicit PluginGrants(std::filesystem::path file) : m_file(std::move(file)) { load(); }
    [[nodiscard]] static PluginGrants& instance();

    // No file yet: a first start with this version. The plugins that already run keep what they had.
    [[nodiscard]] bool firstStart() const { return m_firstStart; }
    [[nodiscard]] bool allows(std::string_view pluginId, const PluginPermissions& requested) const;
    // What the plugin runs with: all it asks for when that was allowed, else only what was allowed before.
    [[nodiscard]] PluginPermissions effective(std::string_view pluginId, const PluginPermissions& requested) const;
    void allow(std::string_view pluginId, const PluginPermissions& permissions);
    void forget(std::string_view pluginId);
    void save();

  private:
    void load();

    andromeda::StateFile m_file;
    // The file as read: a save lays the grants over it, so a newer version's keys stay.
    toml::table m_stored;
    std::map<std::string, PluginPermissions, std::less<>> m_grants;
    bool m_firstStart = false;
  };

  // True when `path` lies inside one of `roots`. Both sides expand `~`, resolve `..` and resolve symlinks of the
  // parts that exist, so a link inside a root that points outside it does not pass.
  [[nodiscard]] bool pathWithin(const std::filesystem::path& path, const std::vector<std::filesystem::path>& roots);

  [[nodiscard]] std::vector<std::filesystem::path> expandRoots(const std::vector<std::string>& roots);

} // namespace scripting
