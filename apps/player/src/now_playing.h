#pragma once

#include <filesystem>
#include <string>

// What the player and the media controls of the desktop show about the playing file.
struct NowPlaying {
  std::string title;
  std::string artist;
  std::string album;
  int track = 0;             // number on the album; 0 when unknown
  std::filesystem::path art; // cover image file; empty when there is none
  bool operator==(const NowPlaying&) const = default;
};
