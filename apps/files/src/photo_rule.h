#pragma once

#include "media_facts.h"

#include <cstdint>
#include <filesystem>
#include <string_view>

// What counts as a photo outside the Pictures folder (docs/design/rulebook/09c-launcher-lock-cc.md 9.20): what a camera
// or a phone took, and a picture saved from a chat. Wallpapers, screenshots, icons, a program's pictures, films and
// what the web is full of do not.
namespace photo_rule {
  // By name, folder and kind alone, before the file is opened. `below` is where the look started (the home folder, a
  // drive): the names above it say nothing.
  [[nodiscard]] bool possible(const std::filesystem::path& file, const std::filesystem::path& below, std::string_view contentType);
  // With what the file says of itself.
  [[nodiscard]] bool isPhoto(const std::filesystem::path& file, const std::filesystem::path& below, std::string_view contentType,
                             const MediaFacts& facts);
  [[nodiscard]] bool isRaw(std::string_view contentType);
} // namespace photo_rule
