#pragma once

#include <cstdint>

struct Config;

// How the compact Shelf looks: files on glass boards, or one list with tabs.
enum class ShelfDesign : std::uint8_t {
  Glass = 0,
  Classic = 1,
};

// [shell.shelf]
struct ShelfSettings {
  ShelfDesign design = ShelfDesign::Glass;

  bool operator==(const ShelfSettings&) const = default;
};

// The Shelf's settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const ShelfSettings& shelfSettings(const Config& config);
