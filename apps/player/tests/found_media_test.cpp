// Which files from the whole computer Player shows: songs and not sounds, films and not their samples, each once.
#include "found_media.h"
#include "music_library.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "found_media_test: {}", what);
      ++g_failures;
    }
  }

  MusicTrack track(const char* artist, const char* album, double seconds) {
    MusicTrack out;
    out.artist = artist;
    out.album = album;
    out.duration = seconds;
    return out;
  }
} // namespace

int main() {
  using namespace found_media;
  expect(isSong(track("Asha", "", 200), 2) && isSong(track("", "Best of", 0), 1), "a name of an artist or an album makes a song");
  expect(!isSong(track("Zedge", "", 9), 2), "but no ringtone");
  expect(isSong(track("", "", 215), 2) && isSong(track("", "", 215), 0), "a long one in stereo is a song without a name");
  expect(!isSong(track("", "", 215), 1) && !isSong(track("", "", 12), 2) && !isSong(track("", "", 0), 2),
         "a voice with one channel, a short sound and one of no known length are none");

  expect(isRecording("/h/Downloads/PTT-20260110-WA0003.opus") && isRecording("/h/Downloads/WhatsApp Ptt 2026-01-10 at 9.12.00.ogg")
             && isRecording("/h/Phone/Voice Recorder/a.m4a") && isRecording("/h/Recordings/Lecture 3.flac"),
         "voice messages and recordings");
  expect(!isRecording("/h/Downloads/Recordings of birds.mp3") && !isRecording("/h/Music/AUD-20260110-WA0003.mp3"), "a song with a like name");

  expect(isSample("/d/Ferry/Sample/sample.mkv") && isSample("/d/Ferry/ferry.2019-SAMPLE.mkv") && !isSample("/d/Free sample songs.mp4"),
         "the sample of a film");

  const fs::path dir = fs::temp_directory_path() / ("found-media-" + std::to_string(getpid()));
  fs::create_directories(dir / "Drive/Tunes");
  fs::create_directory_symlink(dir / "Drive/Tunes", dir / "Music");
  for (const char* name : {"IMG_1.HEIC", "IMG_1.MOV", "IMG_2.MOV"}) {
    std::ofstream(dir / name) << "x";
  }
  expect(isOfPhoto(dir / "IMG_1.MOV") && !isOfPhoto(dir / "IMG_2.MOV") && !isOfPhoto(dir / "IMG_1.mkv"), "the moving part of a photo");

  const FoundMedia found{.files = {{.path = "/mnt/Disk/b.mp3", .size = 4}, {.path = dir / "Drive/Tunes/in.mp3", .size = 1},
                                   {.path = dir / "Music2/c.mp3", .size = 2}, {.path = dir / "a.mp3", .size = 3}},
                         .roots = {dir, "/mnt/Disk"}};
  std::string order;
  for (const FoundFile& file : outside(found, dir / "Music")) {
    order += file.path.filename().string() + " ";
  }
  expect(order == "c.mp3 a.mp3 b.mp3 ", "all outside of the Music folder, also where it is a link; home first");
  expect(away(found, "/run/media/a/Stick/x.mp3") && away({}, dir / "a.mp3") && !away(found, "/mnt/Disk/gone.mp3") && away(found, "/mnt/Disk2/x.mp3"),
         "what is on a drive that is not there");

  SeenFiles seen;
  expect(seen.add("/h/Music/a.mp3", 5) && !seen.add("/h/Downloads/a.mp3", 5) && seen.add("/h/Downloads/a.mp3", 6), "a second copy");
  fs::remove_all(dir);
  return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
