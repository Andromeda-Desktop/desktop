#pragma once

#include "layout/layout_settings.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace andromeda {

  // Rule parsed from a [[workspace]] entry. Exactly one selector is set. A
  // name also declares a persistent member of matching dynamic inventories.
  struct WorkspaceConfig {
    std::string name;
    std::string output;       // optional output selector
    std::optional<int> index; // optional 1-based position selector
    WorkspaceLayoutOverrides layout;
    bool operator==(const WorkspaceConfig&) const = default;
  };

  // A user-defined scratchpad. An empty list means that Andromeda provides the
  // implicit scratchpad named "default" instead.
  struct ScratchpadConfig {
    std::string name;
    std::string spawnWhenEmpty;
    bool hideWhenEmpty = false;
    bool operator==(const ScratchpadConfig&) const = default;
  };

  // Resolved workspace entry for a specific output. Anonymous entries use
  // their current one-based position as the protocol label; `named` keeps an
  // explicit configured name stable across inventory reconciliation.
  struct ResolvedWorkspace {
    std::string name;
    bool named = false;
    ResolvedLayoutConfig layout;
    bool operator==(const ResolvedWorkspace&) const = default;
  };
  struct ResolvedWorkspaceSet {
    bool dynamic = false;
    size_t omittedNamed = 0;
    std::vector<ResolvedWorkspace> workspaces;
    bool operator==(const ResolvedWorkspaceSet&) const = default;
  };

  struct WorkspacesSettings {
    // Re-selecting the active workspace jumps back to the previous one.
    bool backAndForth = false;
    bool emptyAbove = false;
    bool operator==(const WorkspacesSettings&) const = default;
  };

  // The scratchpad definitions of the running config. Call it at use: a reload replaces the object.
  [[nodiscard]] const std::vector<ScratchpadConfig>& scratchpadSettings();

} // namespace andromeda
