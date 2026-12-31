#pragma once

#include "render/core/color.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// The pictures that the editor's Pictures tab shows, for the lock screen and the desktop.
namespace editor {

  enum class PictureKind : std::uint8_t { Photo, Live, Colour };

  struct PictureEntry {
    PictureKind kind = PictureKind::Photo;
    // A file, or "color:#rrggbb".
    std::string value;
    std::string name;
    Color colour;
    // The image of its tile: the file itself; empty for a video or shader until a still of it is known.
    std::string image;
    bool operator==(const PictureEntry&) const = default;
  };

  // The files the user added, Andromeda's own and those of `directory` (one level, by name): the photos, then what
  // moves, then the plain colours. `players`: also the videos and shaders, which only the lock screen plays. Reads the
  // disk: for a worker thread.
  [[nodiscard]] std::vector<PictureEntry> pictureList(const std::filesystem::path& directory, bool players);
  // Whether a dropped or chosen file can be one of them.
  [[nodiscard]] bool isPictureFile(const std::filesystem::path& file, bool players);

} // namespace editor
