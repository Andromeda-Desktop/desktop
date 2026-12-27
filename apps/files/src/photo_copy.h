#pragma once

#include "photo_save.h"

#include <expected>
#include <filesystem>

// Copies of photos and videos to send: smaller, or without the place they were taken. The photo itself is only read. Blocks:
// call off the UI thread.
namespace photo_copy {

  struct Want {
    bool smaller = false; // at most kLongest pixels on the longer side, as a JPEG
    bool place = true;    // keep where it was taken
    [[nodiscard]] bool asItIs() const { return !smaller && place; }
    bool operator==(const Want&) const = default;
  };
  inline constexpr int kLongest = 2048;

  // The copy's path in `folder`, under a name that is free there. A copy that would still hold its place is not made.
  [[nodiscard]] std::expected<std::filesystem::path, photo_save::Problem> make(const std::filesystem::path& file, const std::filesystem::path& folder, Want want,
                                                                               const photo_save::Codec& codec);

} // namespace photo_copy
