#pragma once

#include <optional>
#include <string>

// One config-driven dmenu-style launcher entry. The provider runs `command`, splits
// its stdout into newline-separated candidates, and on activation either runs `exec`
// (with {selection}/{query} substituted) or copies the selection to the clipboard.
struct DmenuEntryConfig {
  // Canonical flat identifier; the [shell.launcher.dmenu.entry.<id>] table key. Used as
  // the provider id suffix (dmenu.<id>) and the usage-tracking key.
  std::string id;
  // Shell string run via /bin/sh -lc; stdout lines become candidates. A tab in a line
  // splits it into title \t description (the raw line is still the selection value).
  std::string command;
  // When set, the activated line is substituted into {selection} and run detached.
  // When unset, the selection is copied to the clipboard.
  std::optional<std::string> exec;
  // Launcher trigger word (e.g. "ssh"), combined with the "/" prefix like
  // the built-in providers (-> "/ssh"). Empty leaves the entry reachable only via
  // global = true, otherwise it is unreachable (surfaced as a config warning).
  std::optional<std::string> prefix;
  std::optional<std::string> label; // Provider overview title; defaults to the id.
  std::optional<std::string> glyph; // Tabler glyph name; defaults to "terminal".
  bool global = false;              // Include results in non-prefixed search.
  bool freeform = false;            // Let typed query text become an activatable result.

  bool operator==(const DmenuEntryConfig&) const = default;
};
