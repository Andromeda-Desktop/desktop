#include "playlist_file.h"

#include <cstdio>

namespace {
  int failures = 0;
  void check(const char* what, bool ok) {
    if (!ok) {
      std::fprintf(stderr, "FAIL %s\n", what);
      ++failures;
    }
  }
} // namespace

int main() {
  const std::filesystem::path folder = "/home/me/Music/Playlists";
  const std::vector<PlaylistEntry> two{
      {.path = "/home/me/Music/Low light/01.flac", .artist = "Oona Vale", .title = "Low light", .duration = 251.6},
      {.path = "/media/usb/song.mp3"}};
  const std::string made = withEntries("", two, folder);
  check("a new list", made == "#EXTM3U\n#EXTINF:252,Oona Vale - Low light\n../Low light/01.flac\n/media/usb/song.mp3\n");
  check("a list without a last line break", withEntries("a.flac", {{.path = folder / "#1.flac"}}, folder) == "a.flac\n./#1.flac\n");
  check("a tag with a line break", withEntries("x\n", {{.path = "/b.ogg", .title = "a\nb"}}, folder) == "x\n#EXTINF:-1,a b\n/b.ogg\n");
  check("a web address stays", withEntries("x\n", {{.path = "https://radio.example/a"}}, folder).ends_with("https://radio.example/a\n")
                                   || withEntries("x\n", {{.path = "https://radio.example/a"}}, folder).ends_with("https:/radio.example/a\n"));

  check("the entry goes with its comment", withoutEntry(made, 0) == "#EXTM3U\n/media/usb/song.mp3\n");
  check("the last entry", withoutEntry(made, 1) == "#EXTM3U\n#EXTINF:252,Oona Vale - Low light\n../Low light/01.flac\n");
  check("no third entry", !withoutEntry(made, 2).has_value() && !withoutEntry("", 0).has_value());
  check("a Windows file", withoutEntry("\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:1,a\r\na.mp3\r\n\r\nb.mp3", 1) ==
                              "\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:1,a\r\na.mp3\r\n\r\n");
  check("the same song twice: only the one asked for", withoutEntry("a\nb\na\n", 2) == "a\nb\n");

  const std::string three = "#EXTM3U\n#EXTINF:1,a\na.mp3\nb.mp3\n#EXTINF:3,c\nc.mp3";
  check("the last entry goes first", withEntryMoved(three, 2, 0) == "#EXTM3U\n#EXTINF:3,c\nc.mp3\n#EXTINF:1,a\na.mp3\nb.mp3\n");
  check("the first entry goes last", withEntryMoved(three, 0, 3) == "#EXTM3U\nb.mp3\n#EXTINF:3,c\nc.mp3\n#EXTINF:1,a\na.mp3\n");
  check("one place down", withEntryMoved(three, 0, 2) == "#EXTM3U\nb.mp3\n#EXTINF:1,a\na.mp3\n#EXTINF:3,c\nc.mp3");
  check("a move to its own place", withEntryMoved(three, 1, 1) == three && withEntryMoved(three, 1, 2) == three);
  check("no such place", !withEntryMoved(three, 3, 0).has_value() && !withEntryMoved(three, 0, 4).has_value());
  check("a file with a byte order mark keeps it in front", withEntryMoved("\xEF\xBB\xBF" "a\nb\n", 1, 0) == "\xEF\xBB\xBF" "b\na\n");

  check("a name as it is", playlistFileName("Late evening") == "Late evening");
  check("a name that is no file name", playlistFileName("  AC/DC ") == "AC-DC" && playlistFileName(".hidden") == "-hidden");
  check("no name", playlistFileName("   ").empty() && playlistFileName("\xFF").empty());
  std::string longName;
  for (int i = 0; i < 150; ++i) {
    longName += "ö";
  }
  check("a long name ends at a letter", playlistFileName(longName).size() == 200);
  check("a free name", freeName("New playlist", {"new Playlist", "New playlist 2"}) == "New playlist 3" && freeName("A", {}) == "A");
  return failures == 0 ? 0 : 1;
}
