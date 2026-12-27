#pragma once

#include "found_media.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <stop_token>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

struct MusicTrack {
  std::filesystem::path path;
  std::string title;
  std::string artist;
  std::string albumArtist;
  std::string album;
  int track = 0;
  int disc = 0;
  std::string year;
  double duration = 0.0; // seconds
  std::int64_t mtimeNs = 0;
  std::int64_t addedNs = 0; // when the file came to this disk, as the first scan that saw it found
  bool hasArt = false; // an embedded cover picture
  bool song = true;    // false: a sound outside of the Music folder, or a file that cannot be read; kept to not read it again
};

struct MusicAlbum {
  std::string title;
  std::string artist; // album artist, else the first track's artist
  std::string year;
  std::vector<std::size_t> tracks; // indices into MusicLibrary::tracks(), in disc/track order
  std::int64_t addedNs = 0;         // of its newest track
  std::filesystem::path art;        // cover image file; empty when the album has none
};

struct LibraryHits;
class LibrarySearch;

struct MusicPlaylist {
  std::string name; // file stem
  std::filesystem::path file;
  std::vector<std::filesystem::path> entries; // absolute paths, in file order
  bool operator==(const MusicPlaylist&) const = default;
};

// The music library: tags read with libavformat on a worker thread (no decoding), cached by path + mtime so a restart
// rescans only changed files. Its songs are all of the Music folder, and those that the file index found elsewhere
// (setFound). Playlists are the .m3u8 files in <music>/Playlists.
class MusicLibrary {
public:
  explicit MusicLibrary(std::filesystem::path root, std::filesystem::path cacheFile);
  ~MusicLibrary();

  MusicLibrary(const MusicLibrary&) = delete;
  MusicLibrary& operator=(const MusicLibrary&) = delete;

  // Starts a scan; `done` runs on the loop thread when the model is replaced: always for the first scan, later only
  // when songs, covers or playlists changed.
  // `finished` runs before that after every scan, with folders() new.
  void scan(std::function<void()> done, std::function<void()> finished = {});
  [[nodiscard]] bool scanning() const noexcept { return m_scanning; }
  [[nodiscard]] bool scanned() const noexcept { return m_scanned; }
  // Not only in its own folder, but on the whole computer.
  [[nodiscard]] bool looksEverywhere() const noexcept { return !m_found->roots.empty(); }
  // For the next scan.
  void setFound(FoundMedia found) { m_found = std::make_shared<const FoundMedia>(std::move(found)); }

  [[nodiscard]] const std::vector<MusicTrack>& tracks() const noexcept { return m_tracks; }
  [[nodiscard]] const std::vector<MusicAlbum>& albums() const noexcept { return m_albums; }
  // The folders of the last scan, without the root: what a change of their files can come from.
  [[nodiscard]] const std::vector<std::filesystem::path>& folders() const noexcept { return m_folders; }
  // Every track once, as the Songs page lists and plays them (songOrder).
  [[nodiscard]] const std::vector<std::size_t>& songs() const noexcept { return m_songs; }
  [[nodiscard]] const std::vector<MusicPlaylist>& playlists() const noexcept { return m_playlists; }
  [[nodiscard]] const MusicTrack* findTrack(std::string_view path) const;
  [[nodiscard]] const MusicAlbum* albumOf(const MusicTrack& track) const; // null for a track without an album tag
  // `artist` empty: the first album with that title.
  [[nodiscard]] const MusicAlbum* findAlbum(std::string_view title, std::string_view artist = {}) const;
  [[nodiscard]] const MusicPlaylist* findPlaylist(std::string_view name) const;
  // Changes to the playlist files. Each reads the playlists again when it worked; the caller replaces its pages then.
  // A new playlist with these songs; its file, nullopt when it cannot be written.
  std::optional<std::filesystem::path> createPlaylist(const std::string& name, const std::vector<std::filesystem::path>& songs);
  bool addToPlaylist(const std::filesystem::path& file, const std::vector<std::filesystem::path>& songs);
  // `song`: what stands at `index`; false when the file changed since and something else does.
  bool removeFromPlaylist(const std::filesystem::path& file, std::size_t index, const std::filesystem::path& song);
  // The same check; the song at `from` goes before the one at `to`.
  bool moveInPlaylist(const std::filesystem::path& file, std::size_t from, std::size_t to, const std::filesystem::path& song);
  // The file under its new name; nullopt when the name is empty or the file did not move.
  std::optional<std::filesystem::path> renamePlaylist(const std::filesystem::path& file, const std::string& name);
  bool trashPlaylist(const std::filesystem::path& file);
  // What the words of `query` find in the last scan.
  [[nodiscard]] LibraryHits search(std::string_view query) const;

  // Conservative, filename-only test used when video output is unavailable.
  [[nodiscard]] static bool hasAudioExtension(const std::filesystem::path& path);

  // Reads the tags of one file (headers only); false when it is not audio. `stop` interrupts a stuck read. `channels`
  // gets their number for a song without an artist and an album, which may take the first frames.
  [[nodiscard]] static bool readTags(const std::filesystem::path& path, MusicTrack& out,
                                     const std::stop_token* stop = nullptr, int* channels = nullptr);
  // Sorts names as the user's language does, with numbers by value: "Vol. 2" before "Vol. 10".
  [[nodiscard]] static std::string orderKey(const std::string& name);
  // In the order of the artist, then the title.
  [[nodiscard]] static std::vector<MusicAlbum> groupAlbums(const std::vector<MusicTrack>& tracks);
  // The albums' tracks, then the tracks without an album tag in the order of `tracks`.
  [[nodiscard]] static std::vector<std::size_t> songOrder(const std::vector<MusicTrack>& tracks,
                                                          const std::vector<MusicAlbum>& albums);
  [[nodiscard]] static MusicPlaylist readPlaylist(const std::filesystem::path& file);
  // A cover.jpg/folder.jpg next to the tracks, else the first embedded picture written to `artDir`. `stop` interrupts it.
  static void findArt(MusicAlbum& album, const std::vector<MusicTrack>& tracks, const std::filesystem::path& artDir,
                      const std::stop_token* stop = nullptr);

private:
  struct Result;
  [[nodiscard]] static std::vector<MusicPlaylist> readPlaylists(const std::filesystem::path& folder);
  [[nodiscard]] std::filesystem::path playlistFolder() const { return m_root / "Playlists"; }
  void reloadPlaylists();
  void writeCache(const std::vector<MusicTrack>& tracks, const std::vector<MusicTrack>& unshown) const;
  bool writeEntries(const std::filesystem::path& file, std::string text, const std::vector<std::filesystem::path>& songs);

  std::filesystem::path m_root;
  std::filesystem::path m_cacheFile;
  std::shared_ptr<const FoundMedia> m_found = std::make_shared<const FoundMedia>();
  std::vector<MusicTrack> m_tracks;
  std::vector<MusicTrack> m_unshown; // no songs, and songs on a drive that is not there: known when it comes back
  std::vector<MusicAlbum> m_albums;
  std::vector<std::size_t> m_songs;
  std::vector<MusicPlaylist> m_playlists;
  struct Lookup {
    std::unordered_map<std::string_view, std::size_t> track; // by path, which the tracks hold
    std::vector<std::size_t> album;                          // by track
  };
  [[nodiscard]] static Lookup lookup(const std::vector<MusicTrack>& tracks, const std::vector<MusicAlbum>& albums);
  Lookup m_lookup;
  std::vector<std::filesystem::path> m_folders;
  bool m_scanned = false;
  std::unique_ptr<LibrarySearch> m_search;
  std::uint64_t m_playlistEdits = 0; // a scan that began before the last one read the old files
  std::atomic<bool> m_scanning = false;
  std::jthread m_worker;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
