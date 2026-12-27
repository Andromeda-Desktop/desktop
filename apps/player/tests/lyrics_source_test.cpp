#include "lyrics_source.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>

using namespace lyrics_source;

namespace {
  int failures = 0;

  void expect(const std::string& what, bool ok) {
    if (!ok) {
      std::println("FAIL {}", what);
      ++failures;
    }
  }
} // namespace

// argv[1]: a song without words in its tags, argv[2]: one with plain words, argv[3]: one with times.
int main(int argc, char** argv) {
  if (argc != 4) {
    return 1;
  }
  const std::filesystem::path bare = argv[1];
  expect("no words", !local(bare).has_value());
  const auto lrc = std::filesystem::path(bare).replace_extension(".lrc");
  std::ofstream(lrc) << "[00:01.00]Beside the song\n";
  const auto besideIt = local(bare);
  expect("a .lrc beside the song", besideIt.has_value() && besideIt->where == Where::Beside && besideIt->lyrics.timed);
  std::ofstream(lrc) << "Caf\xE9 au lait\n";
  const auto old = local(bare);
  expect("an old .lrc that is not UTF-8", old.has_value() && old->lyrics.lines.size() == 1 && old->lyrics.lines[0].text == "Café au lait");
  std::filesystem::remove(lrc);
  const auto plain = local(argv[2]);
  expect("words in the tags", plain.has_value() && plain->where == Where::File && !plain->lyrics.timed && plain->lyrics.lines.size() == 2);
  const auto plainLrc = std::filesystem::path(argv[2]).replace_extension(".lrc");
  std::ofstream(plainLrc) << "[00:02.00]With times\n";
  expect("times beside go before plain words inside", local(argv[2])->where == Where::Beside);
  std::filesystem::remove(plainLrc);
  const auto timed = local(argv[3]);
  expect("times in the tags", timed.has_value() && timed->lyrics.timed && timed->lyrics.lineAt(2.5) == 1);

  const Song song{.path = {}, .title = "Jóga", .artist = "Björk", .album = "Homogenic", .seconds = 305.0};
  const auto one = readAnswer(R"({"trackName":"Joga","instrumental":false,"plainLyrics":"a","syncedLyrics":"[00:01.00]a"})", song);
  expect("one song", one.has_value() && one->answer == Answer::Found && one->lyrics.timed);
  expect("instrumental", readAnswer(R"({"instrumental":true,"plainLyrics":null,"syncedLyrics":null})", song)->answer == Answer::Instrumental);
  const auto list = readAnswer(R"x([
    {"trackName":"Jóga (Live)","artistName":"Björk","duration":305,"plainLyrics":"live"},
    {"trackName":"JOGA","artistName":"Bjork","duration":411,"plainLyrics":"long"},
    {"trackName":"JOGA","artistName":"Bjork","duration":304.2,"plainLyrics":"plain"},
    {"trackName":"Jóga","artistName":"Björk","duration":306,"syncedLyrics":"[00:01.00]timed"}])x", song);
  expect("of a list the one of this length, with times", list->answer == Answer::Found && list->lyrics.lines[0].text == "timed");
  expect("a list without it", readAnswer(R"([{"trackName":"Other","artistName":"Björk","duration":305,"plainLyrics":"x"}])", song)->answer == Answer::Nothing);
  const Song nepali{.path = {}, .title = "रेशम फिरिरी", .artist = "सुन्दर", .album = {}, .seconds = 200.0};
  expect("names without Latin letters", readAnswer(R"([{"trackName":"फूल","artistName":"सुन्दर","duration":200,"plainLyrics":"x"},
    {"trackName":"रेशम  फिरिरी","artistName":"सुन्दर","duration":200,"plainLyrics":"yes"}])", nepali)->lyrics.lines[0].text == "yes");
  expect("damaged", !readAnswer("<html>", song).has_value() && !remembered(song, bare.parent_path() / "none").has_value());
  if (failures == 0) {
    std::println("PASS lyrics source");
  }
  return failures == 0 ? 0 : 1;
}
