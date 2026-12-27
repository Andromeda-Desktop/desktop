#pragma once

#include "config/config_types.h"
#include "config/schema/diagnostics.h"
#include "config/schema/engine.h"
#include "protocols/toml.h"

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

// The top-level config section list. The loader (ConfigService::parseTable), the
// exporter (config_export::serialize), the validator (config_validate), schema path
// resolution and the round-trip test all iterate this table instead of restating the
// sections, so a section cannot exist in one of them and be missing from another.
namespace andromeda::config::schema {

  // One row per schema-backed section. Every closure is derived from the same
  // accessor + section schema, so a row cannot be half-wired (read but not
  // written, validated but not known).
  struct SectionSpec {
    std::string_view name;

    // Reads the section table into its settings in Config. Throws on a hard value error,
    // leaving the member untouched.
    std::function<void(const toml::table& tbl, Config& out, Diagnostics& diag)> read;

    std::function<toml::table(const Config& in)> write;

    std::function<void(const toml::table& tbl, std::vector<std::string>& unknown)> collectUnknown;

    std::function<void(std::vector<std::string>& paths)> listPaths;

    // Reads into a default-constructed section struct: surfaces enum/range diagnostics
    // with no Config to mutate. Throws like read().
    std::function<void(const toml::table& tbl, Diagnostics& diag)> checkAgainstDefaults;

    std::function<bool(const Config& a, const Config& b)> sectionEqual;

    // Keys under this section that are app-managed state rather than user settings,
    // so an "unknown setting" warning would be wrong (wallpaper's default/last/...).
    std::unordered_set<std::string> allowUnknownPaths;

    // Whether `path`, which starts with `name`, is a path in this section. Empty: collectUnknown answers that.
    std::function<bool(const std::vector<std::string>& path)> knowsPath;
  };

  // The row of the section whose settings `at` reaches in a Config: a member pointer, or a callable for a feature's
  // value.
  template <typename T, typename At> SectionSpec makeSection(std::string_view name, At at, const Schema<T>& schema) {
    return SectionSpec{
        .name = name,
        .read =
            [name, at, &schema](const toml::table& tbl, Config& out, Diagnostics& diag) {
              T candidate = std::invoke(at, out);
              readInto(tbl, candidate, schema, name, diag);
              std::invoke(at, out) = std::move(candidate);
            },
        .write = [at, &schema](const Config& in) { return writeTable(std::invoke(at, in), schema); },
        .collectUnknown = [name, &schema](
                              const toml::table& tbl, std::vector<std::string>& unknown
                          ) { collectUnknownKeys(tbl, schema, name, unknown); },
        .listPaths = [name, &schema](std::vector<std::string>& paths) { listSettingPaths(schema, name, paths); },
        .checkAgainstDefaults =
            [name, &schema](const toml::table& tbl, Diagnostics& diag) {
              T defaults{};
              readInto(tbl, defaults, schema, name, diag);
            },
        .sectionEqual =
            [at](const Config& a, const Config& b) { return std::invoke(at, a) == std::invoke(at, b); },
        .allowUnknownPaths = {},
        .knowsPath = {},
    };
  }

  [[nodiscard]] std::span<const SectionSpec> sections();

  // The first rows of sections(), of the root features that follow nothing: [widget.*] is read after them.
  [[nodiscard]] std::span<const SectionSpec> leadingSections();

  [[nodiscard]] const SectionSpec* findSection(std::string_view name);

  // Root keys whose shape is not a plain section schema: named tables (widget),
  // placement structures (desktop_widgets, lockscreen_widgets), the open per-plugin
  // map (plugin_settings), and config meta keys. Their read/write/validate stay
  // hand-written in the owning file; the names live here so the known-root-key set
  // still has exactly one source.
  [[nodiscard]] std::span<const std::string_view> customRootKeys();

  [[nodiscard]] bool isKnownRootKey(std::string_view name);

} // namespace andromeda::config::schema
