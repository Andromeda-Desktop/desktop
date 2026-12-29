#pragma once

#include "layout/layout_settings.h"
#include "qos/policy.h"
#include "settings/identity.h"
#include "settings/layer_rule.h"
#include "settings/window_rule.h"
#include "settings/workspace_axis.h"
#include "settings/workspace_settings.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace andromeda {

  struct Config;
  struct OutputRule;
  struct RootOutputTable;

  // Validation uses the same inventory rules as runtime resolution.
  [[nodiscard]] bool workspaceRuleTargetExists(const Config& config, const WorkspaceConfig& rule);

  // Client identity a compositor may never have received. An unset value matches no pattern; a set but empty one
  // matches a pattern that accepts the empty string, such as `^$`.
  [[nodiscard]] inline std::optional<std::string_view> ruleText(const char* value) {
    return value != nullptr ? std::optional<std::string_view>(value) : std::nullopt;
  }

  inline constexpr uint64_t kStartupRuleDurationMs = 60'000;

  // The shell's layer namespaces start with kShellNamespacePrefix; users' layer rules and older shells use the other.
  inline constexpr std::string_view kShellNamespacePrefix = "andromeda-";
  inline constexpr std::string_view kOldShellNamespacePrefix = "noctalia-";

  [[nodiscard]] inline std::string currentLayerNamespace(std::string_view name) {
    if (!name.starts_with(kOldShellNamespacePrefix)) {
      return std::string(name);
    }
    return std::string(kShellNamespacePrefix) + std::string(name.substr(kOldShellNamespacePrefix.size()));
  }

  // A qos rule an app gets before any user rule; `name` is its config value.
  struct BuiltInQosRule {
    std::string_view appIdPattern;
    std::string_view name;
    qos::Rule rule;
  };
  [[nodiscard]] std::span<const BuiltInQosRule> builtInQosRules();
  // The first built-in rule whose pattern matches `appId`. nullopt = none.
  [[nodiscard]] std::optional<qos::Rule> builtInQos(std::string_view appId);

  [[nodiscard]] ResolvedWindowRule resolveWindowRules(
      const Config& config, std::optional<std::string_view> appId, std::optional<std::string_view> title,
      std::optional<std::string_view> xdgTag, ContentType contentType, const WindowRuleState& state, uint64_t uptimeMs
  );
  [[nodiscard]] ResolvedLayerRule resolveLayerRules(
      const Config& config, std::optional<std::string_view> layerNamespace, LayerShellLayer layer, uint64_t uptimeMs
  );
  // The globals every [[security_context_rule]] matching the client's metadata
  // grants on top of the base allowed set.
  [[nodiscard]] std::vector<std::string>
  securityContextRuleGlobals(const Config& config, const char* sandboxEngine, const char* appId);
  [[nodiscard]] bool anyWindowRuleHasTitlePattern(const Config& config);
  // Return the sole fixed-output inventory containing this zero-based workspace
  // position. Null means no fixed owner or an ambiguous owner.
  [[nodiscard]] const OutputRule* uniqueFixedWorkspaceOwner(const Config& config, size_t index);
  // Return the sole fixed-output inventory containing this exact workspace
  // name. Null means no fixed owner or an ambiguous owner.
  [[nodiscard]] const OutputRule* uniqueFixedWorkspaceOwner(const Config& config, std::string_view name);
  // Descriptor-specific output sections override connector fallbacks.
  [[nodiscard]] const OutputRule* findOutputRule(const Config& config, const OutputIdentity& identity);
  // The root config file's [output] table that governs this display and the keys it sets. Only the table named like
  // the rule findOutputRule picks counts: a connector table that a descriptor table shadows sets nothing. Settings
  // shows these keys read-only and never saves them.
  struct ConfigOwnedOutput {
    std::vector<std::string> tables;
    std::vector<std::string> keys;
    [[nodiscard]] bool sets(std::string_view key) const { return std::ranges::contains(keys, key); }
  };
  [[nodiscard]] ConfigOwnedOutput configOwnedOutput(
      const Config& config, std::span<const RootOutputTable> tables, const OutputIdentity& identity
  );
  // The root config file's connector-named [output] tables that set keys for this display but set nothing, because a
  // descriptor table (displays.toml writes one per changed display) matches it and wins whole.
  [[nodiscard]] std::vector<std::string> shadowedRootOutputTables(
      const Config& config, std::span<const RootOutputTable> tables, const OutputIdentity& identity
  );
  // Direction the output arranges its workspaces along; vertical when no rule matches.
  [[nodiscard]] WorkspaceAxis resolveWorkspaceAxis(const Config& config, const OutputIdentity& identity);
  [[nodiscard]] ResolvedLayoutConfig resolveGlobalLayout(const Config& config);
  [[nodiscard]] ResolvedLayoutConfig
  resolveWorkspaceLayout(const Config& config, const OutputIdentity& identity, std::string_view name, size_t index);
  // Resolve an unnamed dynamic workspace. Its numeric protocol label is not an
  // explicit name selector, so only index rules match it.
  [[nodiscard]] ResolvedLayoutConfig
  resolveUnnamedWorkspaceLayout(const Config& config, const OutputIdentity& identity, size_t index);
  [[nodiscard]] ResolvedWorkspaceSet resolveWorkspacesForOutput(const Config& config, const OutputIdentity& identity);
  // Workspace count a dynamic output never shrinks below.
  [[nodiscard]] size_t resolveDynamicWorkspaceMinimum(const Config& config, const OutputIdentity& identity);

} // namespace andromeda
