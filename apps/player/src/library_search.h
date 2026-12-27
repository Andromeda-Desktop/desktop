#pragma once

#include "music_library.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Finds songs, albums, artists and playlists by the words of a query. Case and accents do not count ("bjork" finds
// "Björk"), the order of the words does not either, and every word has to be somewhere in the item: "low hills" finds
// the song "Low light" by The Hills.
struct LibraryHits {
  struct Artist {
    std::string name;
    std::size_t albums = 0;
    std::size_t firstAlbum = 0; // its cover stands for the artist
  };
  std::vector<std::size_t> songs; // indices in the library's tracks, the best first
  std::vector<std::size_t> albums;
  std::vector<Artist> artists;
  std::vector<std::size_t> playlists;

  [[nodiscard]] std::size_t count() const { return songs.size() + albums.size() + artists.size() + playlists.size(); }
};

class LibrarySearch {
public:
  LibrarySearch() = default;
  // `songs`: the order that equally good songs keep (MusicLibrary::songs()).
  LibrarySearch(const std::vector<MusicTrack>& tracks, const std::vector<MusicAlbum>& albums,
                const std::vector<std::size_t>& songs, const std::vector<MusicPlaylist>& playlists);

  void setPlaylists(const std::vector<MusicPlaylist>& playlists);
  [[nodiscard]] LibraryHits find(std::string_view query) const;

private:
  struct Item {
    std::string name; // folded
    std::string rest; // folded: what else finds it
    std::size_t index = 0;
  };
  std::vector<Item> m_songs;
  std::vector<Item> m_albums;
  std::vector<Item> m_artists;
  std::vector<LibraryHits::Artist> m_artistInfo;
  std::vector<Item> m_playlists;
};

// The same search in names alone.
class NameSearch {
public:
  struct Name {
    std::string name;
    std::string rest; // what else finds it
  };
  NameSearch() = default;
  explicit NameSearch(const std::vector<Name>& names);
  [[nodiscard]] std::vector<std::size_t> find(std::string_view query) const; // the best first

private:
  std::vector<std::pair<std::string, std::string>> m_folded;
};

// Lower case without accents.
[[nodiscard]] std::string foldForSearch(std::string_view text);
// The byte range in `text` of the first place that a word of `query` stands at; {0, 0} without one.
[[nodiscard]] std::pair<std::size_t, std::size_t> searchMatch(std::string_view text, std::string_view query);
