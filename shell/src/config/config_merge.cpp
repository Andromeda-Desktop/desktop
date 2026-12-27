#include "config/config_merge.h"

#include "config/config_migrations.h"
#include "config/config_service.h"
#include "core/log.h"
#include "protocols/path_expand.h"
#include "protocols/setup_layer.h"
#include "protocols/xdg_dirs.h"
#include "util/file_utils.h"

#include <algorithm>
#include <cstdlib>
#include <format>
#include <ranges>
#include <set>
#include <system_error>
#include <utility>

namespace andromeda::config {

  namespace {

    constexpr Logger kLog("config");

    // Sorted *.toml directly in `dir` (non-recursive). Mirrors the root-scan in
    // ConfigService so directory includes load in a stable, predictable order.
    std::vector<std::filesystem::path> sortedTomlInDir(const std::filesystem::path& dir) {
      std::vector<std::filesystem::path> files;
      std::error_code ec;
      if (!std::filesystem::is_directory(dir, ec) || ec) {
        return files;
      }
      for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        // A link that loops or leads into a closed folder has no readable type: it is not a settings file, and no error.
        std::error_code typeEc;
        if (entry.is_regular_file(typeEc) && entry.path().extension() == ".toml") {
          files.push_back(entry.path());
        }
      }
      std::ranges::sort(files);
      return files;
    }

    using paths::canonicalKey;

    struct IncludeEntry {
      std::string value;
      schema::SourceOrigin origin;
    };

    struct IncludeDirective {
      std::vector<IncludeEntry> files;
      bool autoload = true;
      bool hasAutoload = false;
    };

    IncludeDirective readInclude(const std::filesystem::path& path, const toml::table& tbl) {
      IncludeDirective directive;
      const auto* inc = tbl["include"].as_table();
      if (inc == nullptr) {
        return directive;
      }
      if (auto v = (*inc)["autoload"].value<bool>()) {
        directive.autoload = *v;
        directive.hasAutoload = true;
      }
      if (const auto* arr = (*inc)["files"].as_array()) {
        for (const auto& node : *arr) {
          if (auto s = node.value<std::string>()) {
            const auto& src = node.source();
            directive.files.push_back(
                IncludeEntry{std::move(*s), schema::SourceOrigin{path.string(), src.begin.line, src.begin.column}}
            );
          }
        }
      }
      return directive;
    }

    // Forward declaration: parse `path`, then expand it (mutual recursion with the
    // include loop below).
    toml::table
    loadAndExpand(const std::filesystem::path& path, std::set<std::filesystem::path>& visited, MergeResult& out);

    // Expands an already-parsed file: merges its includes first, then overlays the
    // file's own body (minus [include]) so the host file wins. Returns the merged
    // subtree contributed by this file.
    toml::table expandFile(
        const std::filesystem::path& path, const toml::table& parsed, std::set<std::filesystem::path>& visited,
        MergeResult& out
    ) {
      const auto key = canonicalKey(path);
      if (visited.contains(key)) {
        kLog.warn("config include cycle or duplicate skipped: {}", key.string());
        return toml::table{};
      }
      visited.insert(key);
      out.loadedFiles.push_back(key);

      const std::string includingDir = path.parent_path().string();
      const IncludeDirective directive = readInclude(path, parsed);

      toml::table base;
      for (const auto& entry : directive.files) {
        const std::string expanded = FileUtils::expandEnvVars(entry.value);
        const std::filesystem::path target = FileUtils::resolvePath(expanded, includingDir);

        std::error_code ec;
        if (std::filesystem::is_directory(target, ec) && !ec) {
          out.includeDirs.push_back(canonicalKey(target));
          for (const auto& child : sortedTomlInDir(target)) {
            ConfigService::deepMerge(base, loadAndExpand(child, visited, out));
          }
        } else if (std::filesystem::is_regular_file(target, ec) && !ec) {
          ConfigService::deepMerge(base, loadAndExpand(target, visited, out));
        } else {
          if (out.firstError.empty()) {
            out.firstError = std::format("include not found: {}", entry.value);
            out.firstErrorOrigin = entry.origin;
          }
          kLog.warn("config include not found: {} (from {})", target.string(), path.string());
        }
      }

      // Recorded after the includes so the host file's keys win here too.
      out.origins.record(path, parsed);

      // Host wins: the file's own body overlays the includes it pulled in.
      toml::table body = parsed;
      body.erase("include");
      ConfigService::deepMerge(base, body);
      return base;
    }

    toml::table
    loadAndExpand(const std::filesystem::path& path, std::set<std::filesystem::path>& visited, MergeResult& out) {
      toml::table parsed;
      try {
        parsed = toml::parse_file(path.string());
      } catch (const toml::parse_error& e) {
        if (out.firstError.empty()) {
          out.firstError = std::string(e.description());
          out.firstErrorOrigin = parseErrorOrigin(e, path);
        }
        kLog.warn("parse error in {}: {}", path.string(), e.description());
        return toml::table{};
      }
      return expandFile(path, parsed, visited, out);
    }

    // Parses every root file in `dir`, noting any [include].autoload = false, then merges the load set.
    void mergeDir(const std::filesystem::path& dir, std::set<std::filesystem::path>& visited, MergeResult& out) {
      // Phase A — parse every root file, noting any [include].autoload = false.
      struct Root {
        std::filesystem::path path;
        toml::table table;
        bool optOut = false;
      };
      std::vector<Root> roots;
      bool anyOptOut = false;
      for (const auto& path : sortedTomlInDir(dir)) {
        toml::table tbl;
        try {
          tbl = toml::parse_file(path.string());
        } catch (const toml::parse_error& e) {
          if (out.firstError.empty()) {
            out.firstError = std::string(e.description());
            out.firstErrorOrigin = parseErrorOrigin(e, path);
          }
          kLog.warn("parse error in {}: {}", path.string(), e.description());
          continue;
        }
        const IncludeDirective directive = readInclude(path, tbl);
        const bool optOut = directive.hasAutoload && !directive.autoload;
        anyOptOut = anyOptOut || optOut;
        roots.push_back(Root{.path = path, .table = std::move(tbl), .optOut = optOut});
      }

      // Phase B — merge the load set. When any root opts out, only the opting-out
      // roots (and their recursive includes) are loaded; other roots are skipped.
      for (const auto& root : roots) {
        if (anyOptOut && !root.optOut) {
          continue;
        }
        ConfigService::deepMerge(out.merged, expandFile(root.path, root.table, visited, out));
      }
    }

    // Lays the setup in use over the hand-written files. Its settings may come from an older version, so they migrate
    // like the overrides file.
    void overlaySetup(const std::filesystem::path& file, MergeResult& out) {
      out.loadedFiles.push_back(file);
      schema::Diagnostics diag;
      try {
        toml::table layer = toml::parse_file(file.string());
        for (const setup_layer::Path& path : setup_layer::droppedPaths(layer)) {
          setup_layer::drop(out.merged, path);
        }
        if (toml::table* settings = layer["settings"].as_table()) {
          out.origins.record(file, *settings);
          if (const auto version = storedConfigVersion(*settings, diag)) {
            (void)applyPendingConfigMigrations(*settings, out.merged, *version, diag);
          }
          settings->erase(kConfigVersionKey);
          ConfigService::deepMerge(out.merged, *settings);
        }
      } catch (const toml::parse_error& e) {
        diag.fatalAt(parseErrorOrigin(e, file), "setup", std::string(e.description()), "config.syntax");
      }
      for (const auto& entry : diag.entries) {
        if (entry.severity == schema::Diagnostics::Severity::Error && out.firstError.empty()) {
          out.firstError = entry.path + ": " + entry.message;
          out.firstErrorOrigin = entry.origin.valid() ? entry.origin : schema::SourceOrigin{.file = file.string()};
        }
        kLog.warn("setup in use: {}", entry.describe());
      }
    }

  } // namespace

  MergeResult mergeConfigWithIncludes(std::string_view configDir, std::span<const std::filesystem::path> systemDirs) {
    MergeResult out;
    if (configDir.empty()) {
      return out;
    }
    std::set<std::filesystem::path> visited;
    for (const auto& dir : systemDirs) {
      mergeDir(dir, visited, out);
    }
    mergeDir(std::filesystem::path(configDir), visited, out);
    if (const std::filesystem::path setup = setup_layer::file("shell"); setup_layer::exists(setup)) {
      overlaySetup(setup, out);
    }
    return out;
  }

  std::vector<std::filesystem::path> systemConfigDirs(std::string_view configDir) {
    std::error_code ec;
    const auto user = std::filesystem::weakly_canonical(std::filesystem::path(configDir), ec);
    std::vector<std::filesystem::path> dirs;
    for (const std::string& base : xdg::configDirs()) {
      auto dir = std::filesystem::path(base) / "andromeda" / "shell";
      if (std::filesystem::weakly_canonical(dir, ec) != user) {
        dirs.insert(dirs.begin(), std::move(dir));
      }
    }
    return dirs;
  }

} // namespace andromeda::config
