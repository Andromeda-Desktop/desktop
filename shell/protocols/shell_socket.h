#pragma once

#include <string>
#include <string_view>
#include <unistd.h>

// The shell's files in $XDG_RUNTIME_DIR. A shell started before an upgrade still holds the `noctalia-` names.
namespace shell_runtime {

  [[nodiscard]] inline std::string
  path(std::string_view runtime, std::string_view prefix, std::string_view display, std::string_view suffix) {
    std::string out(runtime);
    out.append("/").append(prefix).append(display).append(suffix);
    return out;
  }

  [[nodiscard]] inline std::string socketPath(std::string_view runtime, std::string_view display) {
    return path(runtime, "andromeda-shell-", display, ".sock");
  }

  [[nodiscard]] inline std::string lockPath(std::string_view runtime, std::string_view display) {
    return path(runtime, "andromeda-shell-", display, ".lock");
  }

  [[nodiscard]] inline std::string oldLockPath(std::string_view runtime, std::string_view display) {
    return path(runtime, "noctalia-", display, ".lock");
  }

  [[nodiscard]] inline std::string dmenuSocketPath(std::string_view runtime, std::string_view display) {
    return path(runtime, "andromeda-shell-dmenu-", display, ".sock");
  }

  // Where a client connects: the old socket while only that one exists.
  [[nodiscard]] inline std::string preferExisting(std::string current, std::string old) {
    return ::access(current.c_str(), F_OK) != 0 && ::access(old.c_str(), F_OK) == 0 ? old : current;
  }

  [[nodiscard]] inline std::string clientSocketPath(std::string_view runtime, std::string_view display) {
    return preferExisting(socketPath(runtime, display), path(runtime, "noctalia-", display, ".sock"));
  }

  [[nodiscard]] inline std::string clientDmenuSocketPath(std::string_view runtime, std::string_view display) {
    return preferExisting(dmenuSocketPath(runtime, display), path(runtime, "noctalia-dmenu-", display, ".sock"));
  }

} // namespace shell_runtime
