#include "scripting/plugin_permissions.h"

#include "util/file_utils.h"

#include <algorithm>
#include <sstream>

namespace scripting {

  namespace {

    std::vector<std::string> stringArray(const toml::table& tbl, std::string_view key) {
      std::vector<std::string> out;
      if (const auto* arr = tbl[key].as_array()) {
        for (const auto& node : *arr) {
          if (auto value = node.value<std::string>(); value.has_value() && !value->empty()) {
            out.push_back(std::move(*value));
          }
        }
      }
      return out;
    }

    std::filesystem::path resolvedPath(const std::filesystem::path& path) {
      std::error_code ec;
      auto resolved = std::filesystem::weakly_canonical(path, ec);
      return ec ? path.lexically_normal() : resolved;
    }

    bool rootsCover(const std::vector<std::string>& granted, const std::vector<std::string>& requested) {
      const auto roots = expandRoots(granted);
      return std::ranges::all_of(requested, [&roots](const std::string& root) {
        return pathWithin(FileUtils::expandUserPath(root), roots);
      });
    }

    toml::table grantTable(const PluginPermissions& granted) {
      const auto array = [](const std::vector<std::string>& values) {
        toml::array out;
        for (const auto& value : values) {
          out.push_back(value);
        }
        return out;
      };
      return toml::table{
          {"process", granted.process},
          {"network", granted.network},
          {"clipboard_read", granted.clipboardRead},
          {"environment", granted.environment},
          {"calendar", granted.calendar},
          {"files_read", array(granted.filesRead)},
          {"files_write", array(granted.filesWrite)},
      };
    }

    // True when a rewrite of the entry loses nothing it says: each permission known here comes back with its value.
    bool rewriteKeeps(const toml::table& entry) {
      if (!entry.contains("permissions")) {
        return true;
      }
      const auto* said = entry["permissions"].as_table();
      if (said == nullptr) {
        return false;
      }
      const toml::table written = grantTable(parsePluginPermissions(entry));
      toml::table both = written;
      for (const auto& [key, value] : *said) {
        if (written.contains(key.str())) {
          both.insert_or_assign(key.str(), value);
        }
      }
      return both == written;
    }

    toml::table& tableAt(toml::table& parent, std::string_view key) {
      if (auto* table = parent[key].as_table()) {
        return *table;
      }
      return *parent.insert_or_assign(key, toml::table{}).first->second.as_table();
    }

  } // namespace

  bool PluginPermissions::covers(const PluginPermissions& requested) const {
    return (process || !requested.process) && (network || !requested.network)
        && (clipboardRead || !requested.clipboardRead) && (environment || !requested.environment)
        && (calendar || !requested.calendar)
        && rootsCover(filesRead, requested.filesRead) && rootsCover(filesWrite, requested.filesWrite);
  }

  bool PluginPermissions::empty() const { return *this == PluginPermissions{}; }

  PluginPermissions parsePluginPermissions(const toml::table& root) {
    PluginPermissions out;
    const auto* tbl = root["permissions"].as_table();
    if (tbl == nullptr) {
      return out;
    }
    out.process = (*tbl)["process"].value_or(false);
    out.network = (*tbl)["network"].value_or(false);
    out.clipboardRead = (*tbl)["clipboard_read"].value_or(false);
    out.environment = (*tbl)["environment"].value_or(false);
    out.calendar = (*tbl)["calendar"].value_or(false);
    out.filesRead = stringArray(*tbl, "files_read");
    out.filesWrite = stringArray(*tbl, "files_write");
    return out;
  }

  PluginGrants& PluginGrants::instance() {
    static PluginGrants grants(std::filesystem::path(FileUtils::stateDir()) / "plugin-permissions.toml");
    return grants;
  }

  void PluginGrants::load() {
    const auto text = m_file.read();
    if (!text.has_value()) {
      // A file that is there and cannot be read is no first start.
      m_firstStart = m_file.whole();
      return;
    }
    try {
      bool whole = true;
      m_stored = toml::parse(*text, m_file.path().string());
      for (const auto& [id, node] : m_stored) {
        const auto* tbl = node.as_table();
        if (tbl != nullptr && tbl->contains("permissions")) {
          m_grants.insert_or_assign(std::string(id.str()), parsePluginPermissions(*tbl));
        }
        // Beside the grants only a plugin's id and "version", which names a form not written here, say something known.
        whole = whole && (tbl != nullptr ? rewriteKeeps(*tbl) : id.str() != "version" && !id.str().contains('/'));
      }
      if (!whole) {
        m_file.damaged("some grants cannot be read");
        if (const auto* version = m_stored.get("version"); version != nullptr && !version->is_table()) {
          m_stored.erase("version");
        }
      }
    } catch (const toml::parse_error& e) {
      m_file.damaged(e.what());
    }
  }

  bool PluginGrants::allows(std::string_view pluginId, const PluginPermissions& requested) const {
    const auto it = m_grants.find(pluginId);
    return (it != m_grants.end() ? it->second : PluginPermissions{}).covers(requested);
  }

  PluginPermissions PluginGrants::effective(std::string_view pluginId, const PluginPermissions& requested) const {
    const auto it = m_grants.find(pluginId);
    const PluginPermissions granted = it != m_grants.end() ? it->second : PluginPermissions{};
    return granted.covers(requested) ? requested : granted;
  }

  void PluginGrants::allow(std::string_view pluginId, const PluginPermissions& permissions) {
    m_grants.insert_or_assign(std::string(pluginId), permissions);
  }

  void PluginGrants::forget(std::string_view pluginId) {
    const bool stored = m_stored.erase(pluginId) > 0;
    const auto it = m_grants.find(pluginId);
    const bool granted = it != m_grants.end();
    if (granted) {
      m_grants.erase(it);
    }
    if (stored || granted) {
      save();
    }
  }

  void PluginGrants::save() {
    for (const auto& [id, granted] : m_grants) {
      toml::table& permissions = tableAt(tableAt(m_stored, id), "permissions");
      for (const auto& [key, value] : grantTable(granted)) {
        permissions.insert_or_assign(key.str(), value);
      }
    }
    std::ostringstream text;
    text << m_stored << "\n";
    m_firstStart = false;
    m_file.writeAsync(text.str(), {.fileMode = 0600, .dirMode = 0700, .synced = true});
  }

  std::vector<std::filesystem::path> expandRoots(const std::vector<std::string>& roots) {
    std::vector<std::filesystem::path> out;
    out.reserve(roots.size());
    for (const auto& root : roots) {
      out.push_back(FileUtils::expandUserPath(root));
    }
    return out;
  }

  bool pathWithin(const std::filesystem::path& path, const std::vector<std::filesystem::path>& roots) {
    if (!path.is_absolute()) {
      return false;
    }
    const auto target = resolvedPath(path);
    return std::ranges::any_of(roots, [&target](const std::filesystem::path& root) {
      if (!root.is_absolute()) {
        return false;
      }
      const auto base = resolvedPath(root);
      auto [baseEnd, targetIt] = std::ranges::mismatch(base, target);
      return baseEnd == base.end() || (std::next(baseEnd) == base.end() && baseEnd->empty());
    });
  }

} // namespace scripting
