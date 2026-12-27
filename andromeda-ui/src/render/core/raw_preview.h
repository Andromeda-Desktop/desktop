#pragma once

#include "render/core/image_orientation.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The picture a camera keeps inside its raw files: a JPEG with the look the photo had on the camera's screen. It is there
// at once, where developing the raw data takes seconds. Every offset comes from the file, so each one is checked.
namespace raw_preview {

  // By its ending, in any case: ".nef", "cr3", "a/b.DNG".
  [[nodiscard]] bool isRaw(std::string_view path);

  struct Found {
    std::span<const std::uint8_t> jpeg; // part of the file
    int width = 0;
    int height = 0;
    ImageOrientation orientation = ImageOrientation::Normal; // still to be applied, after the JPEG's own
  };
  // The largest one in the file.
  [[nodiscard]] std::optional<Found> find(std::span<const std::uint8_t> file);
  // The same for a file of which only the parts that matter are read.
  struct Taken {
    std::vector<std::uint8_t> jpeg;
    ImageOrientation orientation = ImageOrientation::Normal;
    int width = 0; // as it lies in the file
    int height = 0;
  };
  [[nodiscard]] std::optional<Taken> read(const std::string& path);

  // When, where and with what it was taken: an EXIF block from its TIFF header, as in a JPEG; empty when there is none.
  // The start of the file is enough for most cameras.
  [[nodiscard]] std::string exif(std::span<const std::uint8_t> file);

} // namespace raw_preview
