#pragma once

#include <string>
#include <vector>

struct Config;

struct MprisConfig {
  std::vector<std::string> blacklist;

  bool operator==(const MprisConfig&) const = default;
};

// The [shell.mpris] settings in a loaded config. A reload or a write of any setting ends the reference: do not store
// it.
[[nodiscard]] const MprisConfig& mprisSettings(const Config& config);
