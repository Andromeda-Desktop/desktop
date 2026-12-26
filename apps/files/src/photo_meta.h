#pragma once

#include "ui/files/photo_edit.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// What a photo file carries beside its pixels (date, place, camera, captions, colour profile), moved into the file an
// edit writes. Works on whole files in memory; every read is bounds-checked, since photos are untrusted input.
namespace photo_meta {

  // The formats an edit can write back as they are. Told by the first bytes, not by the name.
  enum class Format : std::uint8_t { Other, Jpeg, Png, Webp };
  [[nodiscard]] Format formatOf(std::string_view file);
  // An animated PNG or WebP: an edit would keep one frame of it.
  [[nodiscard]] bool animated(std::string_view file);
  // A WebP whose pixels are stored without loss.
  [[nodiscard]] bool losslessWebp(std::string_view file);

  // `encoded` is a new file of the same format as `original`, holding the edited pixels. Returns it with the
  // original's data: EXIF, XMP, captions and an RGB colour profile. Data that describes the old pixels goes: the
  // Orientation becomes 1 and the EXIF size the new one. Of the rest only what is known to be words or numbers comes
  // along: previews, the camera's own note and a program's own data may hold the whole picture, so nothing cropped
  // away or hidden stays in the file. `encoded` alone when the original cannot be read.
  [[nodiscard]] std::string carriedOver(std::string_view original, std::string_view encoded, photo_edit::Size size);

  // The EXIF block (from its TIFF header) of any photo Photos opens: JPEG, PNG, WebP, HEIF, AVIF, JPEG XL, TIFF and raw. Empty
  // when it has none.
  [[nodiscard]] std::string exifOf(std::string_view file);
  // A JPEG with this EXIF block, cleaned as in carriedOver. The JPEG as it came when the block is empty or too large.
  [[nodiscard]] std::string jpegWithExif(std::string_view jpeg, std::string exif, photo_edit::Size size);

  // An EXIF block cleaned as in carriedOver, without the place it was taken.
  [[nodiscard]] std::string exifWithoutPlace(std::string exif);
  // The JPEG with its pixels as they are stored and nothing that tells where it was taken: its GPS data is out of the EXIF
  // block, and what can hold the place in words or a second time is gone: XMP, captions, and whatever follows the picture (a
  // phone's short film, a second picture). None when the file cannot be read.
  [[nodiscard]] std::optional<std::string> jpegWithoutPlace(std::string_view jpeg);

  // The JPEG turned and mirrored by its Orientation tag alone, so its pixels are not stored again; none when the file
  // has EXIF without that tag.
  [[nodiscard]] std::optional<std::string> turnedJpeg(std::string_view jpeg, int turns, bool mirror);

  // The file with its Orientation value blanked. Photos turns JPEGs by that value alone, so two files with the same
  // blanked bytes are the same photo.
  [[nodiscard]] std::string withoutOrientation(std::string_view file);
  // Quarter turns clockwise and mirror that a file's Orientation asks for; 0 and false without one.
  struct Turn {
    int turns = 0;
    bool mirror = false;
  };
  [[nodiscard]] Turn orientationOf(std::string_view jpeg);

} // namespace photo_meta
