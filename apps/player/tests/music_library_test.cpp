// The library's album order, and the length of an MP3 file that does not state it.
#include "music_library.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <print>
#include <string>
#include <unistd.h>

namespace {
  int failures = 0;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      std::println(stderr, "music_library_test: {}", what);
      ++failures;
    }
  }

  MusicTrack track(std::string path, std::string artist, std::string album, std::string albumArtist = {}) {
    MusicTrack t;
    t.path = std::move(path);
    t.artist = std::move(artist);
    t.album = std::move(album);
    t.albumArtist = std::move(albumArtist);
    return t;
  }

  // 128 kbit/s, 44.1 kHz: 417 bytes and 1152 samples per frame.
  std::string silentFrames(int count) {
    std::string frame(417, '\0');
    frame.replace(0, 4, "\xFF\xFB\x90\x64", 4);
    std::string out;
    for (int i = 0; i < count; ++i) {
      out += frame;
    }
    return out;
  }
} // namespace

int main() {
  // An album with an album-artist tag and one without stand in one order, by artist and then by number.
  const auto albums = MusicLibrary::groupAlbums({
      track("/m/a/1.mp3", "Queen", "Vol. 10"),
      track("/m/b/1.mp3", "Queen", "Vol. 2"),
      track("/m/c/1.mp3", "Queen", "Vol. 1", "Queen"),
      track("/m/d/1.mp3", "Air", "Moon", "Air"),
      track("/m/e/1.mp3", "Blur", "Park"),
  });
  std::string order;
  for (const MusicAlbum& album : albums) {
    order += album.artist + " " + album.title + "; ";
  }
  check(order == "Air Moon; Blur Park; Queen Vol. 1; Queen Vol. 2; Queen Vol. 10; ", "album order: " + order);

  const auto file = std::filesystem::temp_directory_path() / std::format("music-library-{}.mp3", getpid());
  {
    // An ID3v1 tag at the end of 1000 frames (26.12 s).
    std::string tag = "TAG";
    tag += std::string("Song") + std::string(26, '\0');
    tag += std::string(95, '\0');
    std::ofstream(file, std::ios::binary) << silentFrames(1000) << tag;
  }
  MusicTrack read;
  check(MusicLibrary::readTags(file, read), "an MP3 file without a length header is read");
  check(std::abs(read.duration - 26.12) < 0.3, std::format("its length is {} s, not 26.12", read.duration));
  check(read.title == "Song", "its title is " + read.title);
  std::filesystem::remove(file);
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
