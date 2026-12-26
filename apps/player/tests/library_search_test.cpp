#include "library_search.h"

#include <chrono>
#include <cstdio>

namespace {
  int failures = 0;
  void check(const char* what, bool ok) {
    if (!ok) {
      std::fprintf(stderr, "FAIL %s\n", what);
      ++failures;
    }
  }
  std::string matched(std::string_view text, std::string_view query) {
    const auto [from, to] = searchMatch(text, query);
    return std::string(text.substr(from, to - from));
  }
} // namespace

int main() {
  check("case and accents do not count", foldForSearch("Björk ÅSA Straße") == "bjork asa strasse");
  check("a broken tag stays searchable", foldForSearch("ab\xFF""c") == "ab?c");

  const auto track = [](const char* title, const char* artist, const char* album) {
    return MusicTrack{.title = title, .artist = artist, .album = album};
  };
  const std::vector<MusicTrack> tracks{track("Slow river", "Mina Rai", "Blossom"),   track("Below the fold", "The Low Hills", "Market days"),
                                       track("Low light", "Oona Vale", "Low light"), track("Night Bus", "Kite", "After hours"),
                                       track("So low", "Kite", "After hours")};
  const std::vector<MusicAlbum> albums{{.title = "After hours", .artist = "Kite", .tracks = {3, 4}},
                                       {.title = "Blossom", .artist = "Mina Rai", .tracks = {0}},
                                       {.title = "Low light", .artist = "Oona Vale", .tracks = {2}},
                                       {.title = "Market days", .artist = "The Low Hills", .tracks = {1}}};
  const LibrarySearch search(tracks, albums, {3, 4, 0, 2, 1}, {{.name = "Late evening"}, {.name = "Slow Sunday"}});
  const LibraryHits low = search.find("LOW");
  check("songs: at the start, at a word, inside a word",
        low.songs == std::vector<std::size_t>{2, 4, 0, 1});
  check("albums: by name, then by their artist", low.albums == std::vector<std::size_t>{2, 3});
  check("the artist with the albums", low.artists.size() == 1 && low.artists[0].name == "The Low Hills" && low.artists[0].albums == 1
                                          && low.artists[0].firstAlbum == 3);
  check("the playlist", low.playlists == std::vector<std::size_t>{1});
  check("all of them", low.count() == 8);
  check("every word counts, in any order", search.find("hills fold").songs == std::vector<std::size_t>{1});
  check("a word that is nowhere finds nothing", search.find("low zebra").count() == 0);
  check("no word finds nothing", search.find("  ").count() == 0);

  check("the match in a name", matched("Below the fold", "LOW") == "low");
  check("the first word that stands there", matched("Market days", "days market") == "Market");
  check("the match keeps its accents", matched("Hej Björk!", "bjork") == "Björk");
  check("an accent of its own belongs to its letter", matched("Bjo\xCC\x88rk", "bjo") == "Bjo\xCC\x88");
  check("a letter that folds to two", matched("Straße", "ss") == "ß");
  check("no match", matched("Kite", "low").empty() && matched("", "low").empty() && matched("Kite", "").empty());

  // Typing stays smooth in a large library.
  std::vector<MusicTrack> many;
  std::vector<std::size_t> order;
  for (std::size_t i = 0; i < 50000; ++i) {
    many.push_back(track(("Song número " + std::to_string(i)).c_str(), "Some artist of many", "An album with a name"));
    order.push_back(i);
  }
  const LibrarySearch large(many, {}, order, {});
  const auto start = std::chrono::steady_clock::now();
  check("every song", large.find("numero 1").songs.size() > 10000);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
  std::printf("50000 songs in %lld ms\n", static_cast<long long>(ms));
  check("in time", ms < 250);
  return failures == 0 ? 0 : 1;
}
