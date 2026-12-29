#pragma once

#include "config/change.h"
#include "protocols/toml.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace andromeda {

  class ConfigStore;

  // Finds, reads and parses the config files into the ConfigStore.
  class ConfigLoader {
  public:
    explicit ConfigLoader(ConfigStore& store) : m_store(store) {}

    // Resolve the user, system, or packaged config and load it. Any error,
    // including a missing explicit path, starts with defaults and leaves the
    // diagnostics for the error banner.
    void load(const char* explicitPath);
    // Replace the root config file. On failure the previous configuration is kept
    // and the generation does not move: a config with a syntax error must not take
    // the session down.
    [[nodiscard]] ConfigReloadResult replace(const std::filesystem::path& explicitPath, std::string& errors);
    // Re-parse. On failure the previous configuration is kept and the generation
    // does not move: a config with a syntax error must not take the session down.
    [[nodiscard]] ConfigReloadResult reload();
    // reload(), unless every watched file is the one the last successful reload read: the watcher's event for a write
    // that an explicit reload already applied then changes nothing. nullopt when it skipped.
    [[nodiscard]] std::optional<ConfigReloadResult> reloadIfChanged();
    // Re-reads the current config file with `overrides` in place of the active runtime overrides and commits the
    // result. A load that fails, or, when `rejectNewDiagnostics`, reports a diagnostic the active configuration did
    // not, changes nothing and lists why in `errors`, one diagnostic per line.
    [[nodiscard]] ConfigReloadResult
    applyOverrides(toml::table overrides, bool rejectNewDiagnostics, std::string& errors);

    // The file the next reload reads. An explicit one is read alone, with no search for another.
    void setRootPath(std::filesystem::path path, bool explicitPath);

  private:
    // A watched file's identity; an atomic rename gives a new inode, an in-place write a new size or change time.
    struct FileStamp {
      bool exists = false;
      std::uint64_t device = 0;
      std::uint64_t inode = 0;
      std::int64_t size = 0;
      std::int64_t modifiedNs = 0;
      std::int64_t changedNs = 0;
      bool operator==(const FileStamp&) const = default;
    };
    static FileStamp stamp(const std::filesystem::path& path);

    ConfigStore& m_store;
    // Taken before the last successful reload read its files, so a write during that read counts as a change. A watch
    // path without a stamp (a new include) counts as changed.
    std::vector<std::pair<std::filesystem::path, FileStamp>> m_loadedStamps;
    bool m_explicitPath = false;
  };

  [[nodiscard]] ConfigLoader& configLoader();

} // namespace andromeda
