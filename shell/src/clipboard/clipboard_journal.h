#pragma once

#include "security/secure_key.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

// The changes made to the saved clipboard history since its index was written, one encrypted record per change, so a copy
// does not rewrite the whole index. A journal belongs to the index that names its id; with any other it counts as absent.
namespace clipboard_journal {

  // Where the next record goes.
  struct Position {
    std::string id;
    std::uint32_t records = 0;
    std::uint64_t bytes = 0; // the file's size; 0 before the first record
  };

  struct ReadResult {
    std::vector<std::vector<std::uint8_t>> records;
    // Empty when a record is damaged or cut off: nothing may be appended, the index is due to be written again.
    std::optional<Position> next;
    bool foreign = false; // the file belongs to another index
  };

  [[nodiscard]] std::string newId();

  // Appends one record and moves `at`. False leaves the records before it as they were.
  [[nodiscard]] bool append(
      const std::filesystem::path& path, const security::SecureKey& key, Position& at,
      std::span<const std::uint8_t> record
  );

  // nullopt when the file is there and cannot be read.
  [[nodiscard]] std::optional<ReadResult>
  read(const std::filesystem::path& path, const security::SecureKey& key, const std::string& id);

} // namespace clipboard_journal
