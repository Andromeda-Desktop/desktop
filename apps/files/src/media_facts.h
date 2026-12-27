#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

// What the photo library knows of a photo or a video without decoding it: read from the first few KiB of the file, or
// from its index for HEIF, MP4 and MOV. Every read is bounds-checked (untrusted input).
struct MediaFacts {
  // Seconds since the epoch: the file's own date (EXIF in JPEG, TIFF and HEIF, the movie header in MP4 and MOV), else
  // the date in its name (IMG-20240512-WA0003.jpg: chat apps strip the EXIF), else the file's time.
  std::int64_t taken = 0;
  int width = 0; // upright; 0: unknown
  int height = 0;
  int seconds = -1;                                 // a video's length; -1: unknown, or a photo
  std::optional<std::pair<double, double>> gps;     // latitude, longitude
  std::string camera;
};

// Blocks: call off the UI thread.
[[nodiscard]] MediaFacts readMediaFacts(const std::filesystem::path& file, std::string_view contentType, std::int64_t mtimeNs);

// Blanks the place in an MP4 or MOV file, whose length stays the same. False: it may hold one in a way that is not known here.
[[nodiscard]] bool blankMoviePlace(const std::filesystem::path& file);

// The local day and time a file name carries: 20240512, 2024-05-12 or 2024_05_12, with an optional time after it.
// Seconds since the epoch of that wall time in this computer's zone.
[[nodiscard]] std::optional<std::int64_t> dateInName(std::string_view name);
