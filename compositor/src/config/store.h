#pragma once

#include "config/change.h"
#include "config/config.h"
#include "protocols/toml.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace andromeda {

  // One loaded configuration and everything learned while loading it: `Config`, diagnostics, the set of files to watch
  // (a config that stops `include`-ing a file must stop watching it), and whether a config file exists. A reload
  // replaces all of them at once. `generation()` counts successful reloads; consumers that cache derived state compare
  // it against the generation they cached at.
  class ConfigStore {
  public:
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

    [[nodiscard]] const Config& config() const { return m_config; }
    // What the file, overrides and settings layers set, before a plain start, the accessibility layer
    // (applyLiveAppearance) and animation.speed resolve config(). Settings read back these values.
    [[nodiscard]] const Config& resolved() const { return m_resolved; }
    // Values set by `andromeda config set`. Every load lays them over the file and its includes; `load` starts without.
    [[nodiscard]] const toml::table& overrides() const { return m_overrides; }
    // The document the active configuration was read from: file, includes, and overrides merged.
    [[nodiscard]] const toml::table& effective() const { return m_effective; }
    [[nodiscard]] const std::vector<ConfigDiagnostic>& diagnostics() const { return m_diagnostics; }
    // Every path whose change can affect the next reload: implicit lookup
    // candidates, the attempted root, and its includes.
    [[nodiscard]] const std::vector<std::filesystem::path>& watchPaths() const { return m_watchPaths; }
    [[nodiscard]] const std::filesystem::path& rootPath() const { return m_rootPath; }
    [[nodiscard]] const std::vector<RootOutputTable>& rootOutputTables() const { return m_rootOutputTables; }
    // The user's config.toml as resolved at the first implicit load; empty for an explicit path.
    [[nodiscard]] std::filesystem::path implicitUserConfig() const {
      return m_implicitCandidates.empty() ? std::filesystem::path{} : m_implicitCandidates.front();
    }
    // True for a config found by the default lookup, false for one named with -c or config-replace.
    [[nodiscard]] bool isImplicitConfig(const std::filesystem::path& path) const {
      return std::ranges::find(m_implicitCandidates, path) != m_implicitCandidates.end();
    }
    // True when the session is running on built-in defaults because no file was
    // found.
    [[nodiscard]] bool fileMissing() const { return m_fileMissing; }
    [[nodiscard]] uint64_t generation() const { return m_generation; }
    [[nodiscard]] bool missingIncludes() const { return m_missingIncludes; }

    // Loader-only writers follow. The read-only API remains above.
    // Keep the active config when a reload fails.
    void beginLoad(const std::vector<std::filesystem::path>& watchPaths);
    void addDiagnostic(ConfigDiagnostic diagnostic);
    // The sink the section readers append to directly.
    [[nodiscard]] std::vector<ConfigDiagnostic>& mutableDiagnostics() { return m_diagnostics; }
    // Ignores duplicates: the same file can be included from several places.
    void addWatchPath(std::filesystem::path path);
    // Put diagnostics back into source order. Readers emit in whatever order they run, and unknown-key reports come
    // last (after a section has finished), so without this the list jumps around the file.
    void sortDiagnostics();
    // Adopt a successfully parsed config and the document it was read from, and bump the generation.
    [[nodiscard]] ConfigReloadResult
    commit(Config&& config, toml::table&& effective, std::filesystem::path rootPath, bool fileMissing);
    void setMissingIncludes(bool missing) { m_missingIncludes = missing; }
    void setRootPath(std::filesystem::path path, bool explicitPath);
    // A plain start (config/plain_start.h): every load from now on leaves the user's extras out of config().
    void setPlain(bool plain) { m_plain = plain; }
    [[nodiscard]] bool plain() const { return m_plain; }
    // True while the packaged config's shortcuts sit under the user's file, which then drops retired shipped lines.
    [[nodiscard]] bool layeredKeybinds() const { return m_layeredKeybinds; }
    void setLayeredKeybinds(bool layered) { m_layeredKeybinds = layered; }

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

    Config m_resolved;
    Config m_config;
    toml::table m_overrides;
    toml::table m_effective;
    std::vector<ConfigDiagnostic> m_diagnostics;
    std::vector<std::filesystem::path> m_watchPaths;
    // Taken before the last successful reload read its files, so a write during that read counts as a change. A watch
    // path without a stamp (a new include) counts as changed.
    std::vector<std::pair<std::filesystem::path, FileStamp>> m_loadedStamps;
    // Captured before configured environment variables are applied. Reloads
    // recheck this fixed search order instead of letting the config redirect
    // its own source through HOME or the XDG variables.
    std::vector<std::filesystem::path> m_implicitCandidates;
    std::filesystem::path m_rootPath;
    std::vector<RootOutputTable> m_rootOutputTables;
    bool m_explicitPath = false;
    bool m_layeredKeybinds = false;
    bool m_plain = false;
    bool m_fileMissing = false;
    bool m_missingIncludes = false;
    uint64_t m_generation = 0;
  };

  // The process-wide store, read by consumers below Server on render paths. The layout and parsing layers take their
  // settings as arguments and do not reach for this.
  [[nodiscard]] ConfigStore& configStore();

} // namespace andromeda
