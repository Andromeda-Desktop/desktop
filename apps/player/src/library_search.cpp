#include "library_search.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <glib.h>
#include <map>
#include <optional>

namespace {
  // The folded letters of one character; nothing for an accent on its own.
  void foldCharacter(std::string_view character, std::string& out) {
    if (character.size() == 1) {
      out.push_back(static_cast<char>(g_ascii_tolower(character.front())));
      return;
    }
    gchar* parts = g_utf8_normalize(character.data(), static_cast<gssize>(character.size()), G_NORMALIZE_ALL);
    if (parts == nullptr) {
      return;
    }
    for (const char* p = parts; *p != '\0'; p = g_utf8_next_char(p)) {
      const gunichar c = g_utf8_get_char(p);
      if (g_unichar_combining_class(c) != 0) {
        continue;
      }
      gchar* folded = g_utf8_casefold(p, g_utf8_next_char(p) - p);
      out += folded;
      g_free(folded);
    }
    g_free(parts);
  }

  // Tags are text of any origin: a byte that is no UTF-8 counts as a character of its own.
  std::size_t characterSize(std::string_view text, std::size_t at) {
    const auto lead = static_cast<unsigned char>(text[at]);
    if (lead < 0x80) {
      return 1;
    }
    const gunichar c = g_utf8_get_char_validated(text.data() + at, static_cast<gssize>(text.size() - at));
    return c == static_cast<gunichar>(-1) || c == static_cast<gunichar>(-2) || c == 0
        ? 1
        : static_cast<std::size_t>(g_unichar_to_utf8(c, nullptr));
  }

  std::vector<std::string> wordsOf(std::string_view query) {
    std::vector<std::string> out;
    const std::string folded = foldForSearch(query);
    std::string_view rest = folded;
    while (!rest.empty()) {
      const std::size_t end = std::min(rest.find_first_of(" \t"), rest.size());
      if (end > 0) {
        out.emplace_back(rest.substr(0, end));
      }
      rest.remove_prefix(std::min(end + 1, rest.size()));
    }
    return out;
  }

  // Where a word stands in a name: at its start, at the start of a word in it, inside a word; nullopt: not there.
  std::optional<int> placeOf(std::string_view name, std::string_view word) {
    std::optional<int> best;
    for (std::size_t at = name.find(word); at != std::string_view::npos; at = name.find(word, at + 1)) {
      if (at == 0) {
        return 0;
      }
      // Only ASCII ends a word: a byte of a longer character is part of one.
      const auto before = static_cast<unsigned char>(name[at - 1]);
      if (before < 0x80 && g_ascii_isalnum(static_cast<char>(before)) == 0) {
        best = 1;
      } else if (!best) {
        best = 2;
      }
    }
    return best;
  }

  // 0 is the best; nullopt when a word is nowhere in the item.
  std::optional<int> rank(std::string_view name, std::string_view rest, const std::vector<std::string>& words) {
    int sum = 0;
    for (const std::string& word : words) {
      if (const auto place = placeOf(name, word)) {
        sum += *place;
      } else if (rest.contains(word)) {
        sum += 4;
      } else {
        return std::nullopt;
      }
    }
    return sum;
  }

  template <typename Items> std::vector<std::size_t> findIn(const Items& items, const std::vector<std::string>& words) {
    std::vector<std::pair<int, std::size_t>> found; // rank, place in items
    for (std::size_t i = 0; i < items.size(); ++i) {
      if (const auto r = rank(items[i].name, items[i].rest, words)) {
        found.emplace_back(*r, i);
      }
    }
    std::ranges::sort(found);
    std::vector<std::size_t> out;
    out.reserve(found.size());
    for (const auto& [r, i] : found) {
      out.push_back(items[i].index);
    }
    return out;
  }
} // namespace

std::string foldForSearch(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t at = 0; at < text.size();) {
    const std::size_t size = characterSize(text, at);
    if (size == 1 && static_cast<unsigned char>(text[at]) >= 0x80) {
      out.push_back('?');
    } else {
      foldCharacter(text.substr(at, size), out);
    }
    at += size;
  }
  return out;
}

std::pair<std::size_t, std::size_t> searchMatch(std::string_view text, std::string_view query) {
  std::string folded;
  std::vector<std::size_t> origin; // folded byte -> the start of its character in `text`
  for (std::size_t at = 0; at < text.size();) {
    const std::size_t size = characterSize(text, at);
    if (size > 1 || static_cast<unsigned char>(text[at]) < 0x80) {
      foldCharacter(text.substr(at, size), folded);
    } else {
      folded.push_back('?');
    }
    origin.resize(folded.size(), at);
    at += size;
  }
  std::size_t first = std::string::npos;
  std::size_t length = 0;
  for (const std::string& word : wordsOf(query)) {
    const std::size_t at = folded.find(word);
    if (at < first || (at == first && at != std::string::npos && word.size() > length)) {
      first = at;
      length = word.size();
    }
  }
  if (first == std::string::npos) {
    return {0, 0};
  }
  // To the end of the last character, accents after it included.
  std::size_t end = origin[first + length - 1];
  end += characterSize(text, end);
  while (end < text.size()) {
    std::string next;
    const std::size_t size = characterSize(text, end);
    if (size > 1) {
      foldCharacter(text.substr(end, size), next);
    }
    if (size == 1 || !next.empty()) {
      break;
    }
    end += size;
  }
  return {origin[first], end};
}

LibrarySearch::LibrarySearch(const std::vector<MusicTrack>& tracks, const std::vector<MusicAlbum>& albums,
                             const std::vector<std::size_t>& songs, const std::vector<MusicPlaylist>& playlists) {
  m_songs.reserve(songs.size());
  for (const std::size_t i : songs) {
    const MusicTrack& t = tracks[i];
    // The line break keeps a word from matching across two tags.
    m_songs.push_back({.name = foldForSearch(t.title), .rest = foldForSearch(t.artist + "\n" + t.album), .index = i});
  }
  m_albums.reserve(albums.size());
  std::map<std::string, LibraryHits::Artist> artists;
  for (std::size_t a = 0; a < albums.size(); ++a) {
    const MusicAlbum& album = albums[a];
    m_albums.push_back({.name = foldForSearch(album.title), .rest = foldForSearch(album.artist), .index = a});
    if (!album.artist.empty()) {
      LibraryHits::Artist& artist = artists.try_emplace(album.artist, LibraryHits::Artist{.name = album.artist, .firstAlbum = a}).first->second;
      ++artist.albums;
    }
  }
  for (auto& [name, artist] : artists) {
    m_artists.push_back({.name = foldForSearch(name), .index = m_artistInfo.size()});
    m_artistInfo.push_back(std::move(artist));
  }
  setPlaylists(playlists);
}

void LibrarySearch::setPlaylists(const std::vector<MusicPlaylist>& playlists) {
  m_playlists.clear();
  for (std::size_t p = 0; p < playlists.size(); ++p) {
    m_playlists.push_back({.name = foldForSearch(playlists[p].name), .index = p});
  }
}

NameSearch::NameSearch(const std::vector<Name>& names) {
  m_folded.reserve(names.size());
  for (const Name& one : names) {
    m_folded.emplace_back(foldForSearch(one.name), foldForSearch(one.rest));
  }
}

std::vector<std::size_t> NameSearch::find(std::string_view query) const {
  const std::vector<std::string> words = wordsOf(query);
  std::vector<std::pair<int, std::size_t>> found;
  for (std::size_t i = 0; !words.empty() && i < m_folded.size(); ++i) {
    if (const auto r = rank(m_folded[i].first, m_folded[i].second, words)) {
      found.emplace_back(*r, i);
    }
  }
  std::ranges::sort(found);
  std::vector<std::size_t> out;
  out.reserve(found.size());
  for (const auto& [r, i] : found) {
    out.push_back(i);
  }
  return out;
}

LibraryHits LibrarySearch::find(std::string_view query) const {
  const std::vector<std::string> words = wordsOf(query);
  if (words.empty()) {
    return {};
  }
  LibraryHits out{.songs = findIn(m_songs, words), .albums = findIn(m_albums, words), .playlists = findIn(m_playlists, words)};
  for (const std::size_t artist : findIn(m_artists, words)) {
    out.artists.push_back(m_artistInfo[artist]);
  }
  return out;
}
