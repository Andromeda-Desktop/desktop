#pragma once

#include <cstdint>
#include <string>

struct Config;

enum class StorageKeySource : std::uint8_t {
  SecretService = 0,
  File = 1,
};

// [storage]
struct StorageConfig {
  StorageKeySource keySource = StorageKeySource::SecretService;
  std::string keyFile;

  bool operator==(const StorageConfig&) const = default;
};

// The storage settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const StorageConfig& storageSettings(const Config& config);
