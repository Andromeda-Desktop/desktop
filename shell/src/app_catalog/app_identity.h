#pragma once

#include "app_catalog/desktop_entry.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace app_identity {

  struct ResolvedRunningApp {
    std::string runningAppId;
    std::string runningLower;
    DesktopEntry entry;
  };

  [[nodiscard]] bool matchesLower(
      std::string_view valueLower, std::string_view idLower, std::string_view startupWmClassLower,
      std::string_view nameLower
  );

  [[nodiscard]] bool desktopEntryMatchesLower(const DesktopEntry& entry, std::string_view valueLower);

  // Best-effort lookup by app id, StartupWMClass, and unambiguous identity tokens. A NoDisplay entry matches only
  // exactly (id, StartupWMClass or name), so a hidden helper never claims another app's window by a shared token.
  [[nodiscard]] std::optional<DesktopEntry> findDesktopEntry(
      std::string_view appKey, std::span<const DesktopEntry> allEntries,
      std::span<const DesktopEntry> priorityEntries = {}
  );

  // Exact lookup only: desktop-entry id or StartupWMClass (verbatim, or ignoring case and . - _),
  // then display name. Skips the id-tail and shared-token heuristics of findDesktopEntry.
  std::optional<DesktopEntry> findDesktopEntryExact(std::string_view appKey, std::span<const DesktopEntry> allEntries);

  [[nodiscard]] DesktopEntry
  resolveRunningDesktopEntry(std::string_view runningAppId, std::span<const DesktopEntry> allEntries);

  [[nodiscard]] std::vector<ResolvedRunningApp> resolveRunningApps(
      std::span<const std::string> runningAppIds, std::span<const DesktopEntry> allEntries,
      std::span<const DesktopEntry> priorityEntries = {}
  );

} // namespace app_identity
