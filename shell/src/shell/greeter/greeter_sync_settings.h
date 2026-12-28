#pragma once

#include <string>

struct Config;

struct ShellGreeterSyncConfig {
  // Optional shell prefix before the apply helper and staging directory. Legacy
  // sync accepts the configured escalator directly. Secure sync also appends
  // --sync, so that prefix must ultimately invoke pkexec to provide PKEXEC_UID.
  // Empty selects the protocol's default escalator.
  std::string privilegeCommand;
  bool autoSync = true;

  bool operator==(const ShellGreeterSyncConfig&) const = default;
};

// The [shell.greeter_sync] settings in a loaded config. A reload or a write of any setting ends the reference: do not
// store it.
[[nodiscard]] const ShellGreeterSyncConfig& greeterSyncSettings(const Config& config);
