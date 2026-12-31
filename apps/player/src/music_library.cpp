#include "music_library.h"

#include "library_search.h"
#include "playlist_file.h"

#include "protocols/async_file_writer.h"
#include "protocols/uri.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/sys/sys.h"

#include <algorithm>
#include <fcntl.h>
#include <fstream>
#include <unistd.h>
#include <thread>
#include <format>
#include <gio/gio.h>
#include <iterator>
#include <map>
#include <nlohmann/json.hpp>
#include <sys/stat.h>
#include <unordered_map>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
}

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("library");
  constexpr int kCacheVersion = 3; // 3: the length of files that do not state it

  std::string owned(gchar* text) {
    std::string out = text != nullptr ? text : "";
    g_free(text);
    return out;
  }

  std::int64_t mtimeOf(const fs::path& path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 ? sys::mtimeNs(st) : 0;
  }

  // A copied song often keeps the date of the original: the day the file was made here tells more, where the disk notes it.
  std::int64_t addedOf(const fs::path& path) {
#if defined(__APPLE__)
    struct stat st {};
    if (::stat(path.c_str(), &st) == 0) {
      return static_cast<std::int64_t>(st.st_birthtimespec.tv_sec) * 1'000'000'000 + st.st_birthtimespec.tv_nsec;
    }
#elif defined(STATX_BTIME)
    struct statx stx {};
    if (::statx(AT_FDCWD, path.c_str(), 0, STATX_BTIME, &stx) == 0 && (stx.stx_mask & STATX_BTIME) != 0 && stx.stx_btime.tv_sec > 0) {
      return static_cast<std::int64_t>(stx.stx_btime.tv_sec) * 1'000'000'000 + stx.stx_btime.tv_nsec;
    }
#endif
    return mtimeOf(path);
  }

  std::optional<std::string> readWhole(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(in), {}};
    return in.is_open() && !in.bad() ? std::optional(std::move(text)) : std::nullopt;
  }

  // Writes the playlist that held `before` (nullopt: a new one); a file that another program changed since stays.
  bool writePlaylist(const fs::path& file, const std::string& text, const std::optional<std::string>& before) {
    return andromeda::writeFileReplacing(file, text, {.synced = true, .mayReplace = [&before](const fs::path& target) {
                                           std::error_code ec;
                                           return before.has_value() ? readWhole(target) == before : !fs::exists(target, ec);
                                         }});
  }

  std::vector<PlaylistEntry> entriesOf(const std::vector<MusicTrack>& tracks, const std::vector<fs::path>& songs) {
    std::vector<PlaylistEntry> entries;
    entries.reserve(songs.size());
    for (const fs::path& song : songs) {
      const auto track = std::ranges::lower_bound(tracks, song, {}, &MusicTrack::path); // the scan sorts them
      if (track != tracks.end() && track->path == song) {
        entries.push_back({.path = song, .artist = track->artist, .title = track->title, .duration = track->duration});
      } else {
        entries.push_back({.path = song});
      }
    }
    return entries;
  }

  // One entry as the person saw it: the song, and how often the list holds it above.
  struct Seen {
    fs::path song;
    std::size_t above = 0;
  };

  Seen seenAt(const std::vector<fs::path>& entries, std::size_t index, const fs::path& song) {
    const auto end = entries.begin() + static_cast<std::ptrdiff_t>(std::min(index, entries.size()));
    return {.song = song, .above = static_cast<std::size_t>(std::count(entries.begin(), end, song))};
  }

  std::optional<std::size_t> placeOf(const std::vector<fs::path>& entries, const Seen& seen) {
    std::size_t above = seen.above;
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (entries[i] == seen.song && above-- == 0) {
        return i;
      }
    }
    return std::nullopt;
  }

  // Where a queued rename took `file`.
  fs::path nowAt(const std::map<fs::path, fs::path>& renamed, fs::path file) {
    std::error_code ec;
    while (!fs::exists(file, ec)) {
      const auto next = renamed.find(file);
      if (next == renamed.end()) {
        break;
      }
      file = next->second;
    }
    return file;
  }

  // "3/12" -> 3
  int leadingNumber(const char* value) { return value != nullptr ? std::atoi(value) : 0; }

  nlohmann::json toJson(const MusicTrack& t) {
    return {{"path", t.path.string()}, {"title", t.title}, {"artist", t.artist}, {"albumArtist", t.albumArtist},
            {"album", t.album}, {"track", t.track}, {"disc", t.disc}, {"year", t.year}, {"duration", t.duration},
            {"mtime", t.mtimeNs}, {"added", t.addedNs}, {"art", t.hasArt}, {"song", t.song}};
  }

  MusicTrack fromJson(const nlohmann::json& j) {
    MusicTrack t;
    t.path = j.value("path", "");
    t.title = j.value("title", "");
    t.artist = j.value("artist", "");
    t.albumArtist = j.value("albumArtist", "");
    t.album = j.value("album", "");
    t.track = j.value("track", 0);
    t.disc = j.value("disc", 0);
    t.year = j.value("year", "");
    t.duration = j.value("duration", 0.0);
    t.mtimeNs = j.value("mtime", std::int64_t{0});
    t.addedNs = j.value("added", std::int64_t{0});
    t.hasArt = j.value("art", false);
    t.song = j.value("song", true);
    return t;
  }
} // namespace

struct MusicLibrary::Result {
  std::vector<MusicTrack> tracks;
  std::vector<MusicTrack> unshown;
  std::vector<MusicAlbum> albums;
  std::vector<std::size_t> songs;
  std::vector<MusicPlaylist> playlists;
  std::vector<fs::path> folders;
  std::unique_ptr<LibrarySearch> search;
  Lookup lookup;
};

bool MusicLibrary::hasAudioExtension(const fs::path& path) {
  std::string ext = path.extension().string();
  std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  static constexpr std::string_view kExts[] = {".flac", ".mp3", ".ogg", ".oga", ".opus", ".m4a", ".aac", ".wav", ".wv", ".ape", ".alac",
                                               ".aiff", ".aif", ".aifc", ".wma", ".mka", ".mpc", ".tta", ".dsf"};
  return std::ranges::find(kExts, ext) != std::end(kExts);
}

MusicLibrary::MusicLibrary(fs::path root, fs::path cacheFile) : m_root(std::move(root)), m_cacheFile(std::move(cacheFile)) {}

MusicLibrary::~MusicLibrary() {
  *m_alive = false;
  // jthread joins: a scan in progress finishes reading its current file first.
}

bool MusicLibrary::readTags(const fs::path& path, MusicTrack& out, const std::stop_token* stop, int* channels) {
  AVFormatContext* ctx = avformat_alloc_context();
  if (ctx == nullptr) {
    return false;
  }
  // A quit interrupts a read stuck on a slow mount.
  if (stop != nullptr) {
    ctx->interrupt_callback = {
        .callback = [](void* data) { return static_cast<const std::stop_token*>(data)->stop_requested() ? 1 : 0; },
        .opaque = const_cast<std::stop_token*>(stop)};
  }
  AVDictionary* options = nullptr;
  // Tags and duration only: probe little and decode nothing beyond the headers.
  av_dict_set(&options, "probesize", "65536", 0);
  av_dict_set(&options, "analyzeduration", "0", 0);
  const int opened = avformat_open_input(&ctx, path.c_str(), nullptr, &options);
  av_dict_free(&options);
  if (opened != 0) {
    return false; // avformat_open_input frees ctx on failure
  }
  // Headers only: av_find_best_stream needs find_stream_info, so pick the first audio stream that is not cover art.
  int audio = -1;
  for (unsigned i = 0; i < ctx->nb_streams && audio < 0; ++i) {
    const AVStream* st = ctx->streams[i];
    if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && (st->disposition & AV_DISPOSITION_ATTACHED_PIC) == 0) {
      audio = static_cast<int>(i);
    }
  }
  if (audio < 0) {
    avformat_close_input(&ctx);
    return false;
  }
  const auto get = [&](const char* key) -> const char* {
    if (const AVDictionaryEntry* e = av_dict_get(ctx->metadata, key, nullptr, 0)) {
      return e->value;
    }
    if (const AVDictionaryEntry* e = av_dict_get(ctx->streams[audio]->metadata, key, nullptr, 0)) {
      return e->value;
    }
    return nullptr;
  };
  const auto text = [&](const char* key) {
    const char* v = get(key);
    return v != nullptr ? owned(g_utf8_make_valid(v, -1)) : std::string();
  };
  out.path = path;
  out.title = text("title");
  if (out.title.empty()) {
    out.title = owned(g_filename_display_name(path.stem().c_str()));
  }
  out.artist = text("artist");
  out.albumArtist = text("album_artist");
  out.album = text("album");
  out.track = leadingNumber(get("track"));
  out.disc = leadingNumber(get("disc"));
  out.year = text("date").substr(0, 4);
  for (unsigned i = 0; i < ctx->nb_streams; ++i) {
    out.hasArt = out.hasArt || (ctx->streams[i]->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;
  }
  const auto length = [&] {
    const AVStream* stream = ctx->streams[audio];
    return ctx->duration > 0                                ? static_cast<double>(ctx->duration) / AV_TIME_BASE
        : stream->duration > 0 && stream->time_base.den > 0 ? static_cast<double>(stream->duration) * av_q2d(stream->time_base)
                                                            : 0.0;
  };
  out.duration = length();
  // An MP3 or AAC file without a length header: the first frames tell the bit rate, and that the length.
  if (out.duration <= 0.0 && avformat_find_stream_info(ctx, nullptr) >= 0) {
    out.duration = length();
  }
  if (channels != nullptr && out.artist.empty() && out.album.empty()) {
    const AVCodecParameters* codec = ctx->streams[audio]->codecpar;
    if (codec->ch_layout.nb_channels == 0) {
      avformat_find_stream_info(ctx, nullptr);
    }
    *channels = codec->ch_layout.nb_channels;
  }
  out.mtimeNs = mtimeOf(path);
  avformat_close_input(&ctx);
  return true;
}

std::string MusicLibrary::orderKey(const std::string& name) {
  return owned(g_utf8_collate_key_for_filename(name.c_str(), -1));
}

std::vector<MusicAlbum> MusicLibrary::groupAlbums(const std::vector<MusicTrack>& tracks) {
  // With an album artist the album is (album artist, album). Without one, the tracks of one album share its folder
  // (a compilation tags each track's own artist), so the key is (album, folder); a CD1/Disc 2 folder counts as its
  // parent.
  const auto folderOf = [](const fs::path& path) {
    fs::path dir = path.parent_path();
    std::string name = dir.filename().string();
    std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (name.starts_with("cd") || name.starts_with("disc") || name.starts_with("disk")) {
      dir = dir.parent_path();
    }
    return dir.string();
  };
  std::map<std::pair<std::string, std::string>, MusicAlbum> byKey;
  std::map<std::pair<std::string, std::string>, bool> mixedArtists;
  for (std::size_t i = 0; i < tracks.size(); ++i) {
    const MusicTrack& t = tracks[i];
    if (t.album.empty()) {
      continue;
    }
    const auto key = !t.albumArtist.empty() ? std::pair{"artist:" + t.albumArtist, t.album}
                                            : std::pair{"folder:" + folderOf(t.path), t.album};
    MusicAlbum& album = byKey[key];
    if (album.tracks.empty()) {
      album.title = t.album;
      album.artist = !t.albumArtist.empty() ? t.albumArtist : t.artist;
      album.year = t.year;
    } else if (t.albumArtist.empty() && t.artist != album.artist) {
      mixedArtists[key] = true;
    }
    album.tracks.push_back(i);
    album.addedNs = std::max(album.addedNs, t.addedNs);
  }
  for (const auto& [key, mixed] : mixedArtists) {
    byKey[key].artist = "Various Artists";
  }
  struct Ordered {
    std::string artist;
    std::string title;
    MusicAlbum album;
  };
  std::vector<Ordered> ordered;
  ordered.reserve(byKey.size());
  for (auto& [key, album] : byKey) {
    std::ranges::sort(album.tracks, [&](std::size_t a, std::size_t b) {
      const MusicTrack& x = tracks[a];
      const MusicTrack& y = tracks[b];
      return std::tie(x.disc, x.track, x.path) < std::tie(y.disc, y.track, y.path);
    });
    std::string artist = orderKey(album.artist);
    std::string title = orderKey(album.title);
    ordered.push_back({.artist = std::move(artist), .title = std::move(title), .album = std::move(album)});
  }
  std::ranges::stable_sort(ordered, [](const Ordered& a, const Ordered& b) {
    return std::tie(a.artist, a.album.artist, a.title) < std::tie(b.artist, b.album.artist, b.title);
  });
  std::vector<MusicAlbum> out;
  out.reserve(ordered.size());
  for (Ordered& entry : ordered) {
    out.push_back(std::move(entry.album));
  }
  return out;
}

std::vector<std::size_t> MusicLibrary::songOrder(const std::vector<MusicTrack>& tracks,
                                                 const std::vector<MusicAlbum>& albums) {
  std::vector<std::size_t> out;
  out.reserve(tracks.size());
  for (const MusicAlbum& album : albums) {
    out.insert(out.end(), album.tracks.begin(), album.tracks.end());
  }
  for (std::size_t i = 0; i < tracks.size(); ++i) {
    if (tracks[i].album.empty()) {
      out.push_back(i);
    }
  }
  return out;
}

MusicPlaylist MusicLibrary::readPlaylist(const fs::path& file) {
  MusicPlaylist out{.name = file.stem().string(), .file = file, .entries = {}};
  std::ifstream in(file);
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (line.starts_with("\xEF\xBB\xBF")) {
      line.erase(0, 3);
    }
    if (line.empty() || line.front() == '#') {
      continue;
    }
    // Paths are bytes on Linux, so a Latin-1 .m3u still names its files; URLs go to mpv as they are.
    if (line.starts_with("file://")) {
      if (auto file = uri::pathFromFileUri(line)) {
        line = *file;
      }
    } else if (line.find("://") != std::string::npos) {
      out.entries.emplace_back(line);
      continue;
    }
    fs::path entry = line;
    // Relative entries are relative to the playlist file, so playlists stay portable.
    out.entries.push_back(entry.is_absolute() ? entry.lexically_normal() : (file.parent_path() / entry).lexically_normal());
  }
  return out;
}

void MusicLibrary::findArt(MusicAlbum& album, const std::vector<MusicTrack>& tracks, const fs::path& artDir,
                           const std::stop_token* stop) {
  if (album.tracks.empty()) {
    return;
  }
  std::error_code ec;
  const fs::path folder = tracks[album.tracks.front()].path.parent_path();
  for (const char* name : {"cover.jpg", "cover.png", "folder.jpg", "folder.png", "front.jpg", "Cover.jpg", "Folder.jpg"}) {
    if (fs::is_regular_file(folder / name, ec)) {
      album.art = folder / name;
      return;
    }
  }
  const auto withArt = std::ranges::find_if(album.tracks, [&](std::size_t i) { return tracks[i].hasArt; });
  if (withArt == album.tracks.end()) {
    return;
  }
  const MusicTrack& source = tracks[*withArt];
  // Keyed by the source file, so albums that share a title never share a cover; a retagged file is newer than it.
  gchar* sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, source.path.c_str(), -1);
  const fs::path cached = artDir / (std::string(sum) + ".img");
  g_free(sum);
  struct stat cachedStat{};
  if (::stat(cached.c_str(), &cachedStat) == 0
      && sys::mtimeNs(cachedStat) >= source.mtimeNs) {
    album.art = cached;
    return;
  }
  AVFormatContext* ctx = avformat_alloc_context();
  if (ctx == nullptr) {
    return;
  }
  if (stop != nullptr) {
    ctx->interrupt_callback = {
        .callback = [](void* data) { return static_cast<const std::stop_token*>(data)->stop_requested() ? 1 : 0; },
        .opaque = const_cast<std::stop_token*>(stop)};
  }
  AVDictionary* options = nullptr;
  // The cover is a header block (FLAC PICTURE, ID3 APIC, MP4 covr): nothing past the headers is needed.
  av_dict_set(&options, "probesize", "65536", 0);
  av_dict_set(&options, "analyzeduration", "0", 0);
  const int opened = avformat_open_input(&ctx, source.path.c_str(), nullptr, &options);
  av_dict_free(&options);
  if (opened != 0) {
    return;
  }
  // The cover packet is read with the headers; the bytes are a complete JPEG or PNG file.
  for (unsigned i = 0; i < ctx->nb_streams; ++i) {
    const AVStream* st = ctx->streams[i];
    if ((st->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0 && st->attached_pic.size > 0) {
      fs::create_directories(artDir, ec);
      // Per thread: the scan and the player's lookup for a file outside the library can write the same cover.
      const fs::path tmp = std::format("{}.{}.{}.tmp", cached.string(), ::getpid(),
                                       std::hash<std::thread::id>{}(std::this_thread::get_id()));
      std::ofstream out(tmp, std::ios::binary);
      out.write(reinterpret_cast<const char*>(st->attached_pic.data), st->attached_pic.size);
      out.close();
      // A short write (disk full) must not become the cached cover.
      if (out && (fs::rename(tmp, cached, ec), !ec)) {
        album.art = cached;
      } else {
        fs::remove(tmp, ec);
      }
      if (album.art.empty() && fs::is_regular_file(cached, ec)) {
        album.art = cached; // the other writer won the rename
      }
      break;
    }
  }
  avformat_close_input(&ctx);
}

const MusicAlbum* MusicLibrary::findAlbum(std::string_view title, std::string_view artist) const {
  const auto it = std::ranges::find_if(m_albums, [&](const MusicAlbum& a) {
    return a.title == title && (artist.empty() || a.artist == artist);
  });
  return it != m_albums.end() ? &*it : nullptr;
}

MusicLibrary::Lookup MusicLibrary::lookup(const std::vector<MusicTrack>& tracks, const std::vector<MusicAlbum>& albums) {
  Lookup out;
  out.track.reserve(tracks.size());
  for (std::size_t i = 0; i < tracks.size(); ++i) {
    out.track.emplace(tracks[i].path.native(), i);
  }
  out.album.assign(tracks.size(), albums.size());
  for (std::size_t a = 0; a < albums.size(); ++a) {
    for (const std::size_t track : albums[a].tracks) {
      out.album[track] = a;
    }
  }
  return out;
}

const MusicTrack* MusicLibrary::findTrack(std::string_view path) const {
  const auto it = m_lookup.track.find(path);
  return it != m_lookup.track.end() ? &m_tracks[it->second] : nullptr;
}

const MusicAlbum* MusicLibrary::albumOf(const MusicTrack& track) const {
  const auto index = static_cast<std::size_t>(&track - m_tracks.data());
  const std::size_t album = index < m_lookup.album.size() ? m_lookup.album[index] : m_albums.size();
  return album < m_albums.size() ? &m_albums[album] : nullptr;
}

const MusicPlaylist* MusicLibrary::findPlaylist(std::string_view name) const {
  const auto it = std::ranges::find_if(m_playlists, [&](const MusicPlaylist& p) { return p.name == name; });
  return it != m_playlists.end() ? &*it : nullptr;
}

std::vector<MusicPlaylist> MusicLibrary::readPlaylists(const fs::path& folder) {
  std::vector<MusicPlaylist> out;
  std::error_code ec;
  for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->path().extension() == ".m3u8" || it->path().extension() == ".m3u") {
      out.push_back(readPlaylist(it->path()));
    }
  }
  std::ranges::sort(out, {}, [](const MusicPlaylist& list) { return orderKey(list.name); });
  return out;
}

void MusicLibrary::reloadPlaylists() {
  m_playlists = readPlaylists(playlistFolder());
  if (m_search != nullptr) {
    m_search->setPlaylists(m_playlists);
  }
}

void MusicLibrary::show(const Pending& pending) {
  const auto list = std::ranges::find(m_playlists, pending.file, &MusicPlaylist::file);
  if (pending.apply && list != m_playlists.end()) {
    pending.apply(list->entries);
  }
}

MusicLibrary::Entries MusicLibrary::entriesShown(const fs::path& file) const {
  const auto list = std::ranges::find(m_playlists, file, &MusicPlaylist::file);
  return list != m_playlists.end() ? list->entries : Entries{};
}

void MusicLibrary::changePlaylists(Pending pending, std::function<std::optional<fs::path>()> change, PlaylistFile done) {
  ++m_playlistEdits;
  show(pending);
  if (m_search != nullptr) {
    m_search->setPlaylists(m_playlists);
  }
  m_pending.push_back(std::move(pending));
  const auto changed = std::make_shared<std::optional<fs::path>>();
  const auto read = std::make_shared<std::vector<MusicPlaylist>>();
  andromeda::runFileOpAsync(
      [change = std::move(change), changed, read, folder = playlistFolder()] {
        *changed = change();
        *read = readPlaylists(folder); // here: no later change has run yet
        return changed->has_value();
      },
      [this, alive = m_alive, changed, read, trashed = m_trashed, done = std::move(done)](bool ok) {
        if (!*alive) {
          return;
        }
        const Pending landed = std::move(m_pending.front());
        m_pending.pop_front();
        if (!ok && landed.stands != nullptr && landed.stands == m_stands) {
          m_stands = std::make_shared<bool>(true);
          for (Pending& later : m_pending) {
            if (later.stands == landed.stands) {
              later.apply = nullptr; // asked of a list that did not come to be
            }
          }
        }
        ++m_playlistEdits;
        m_playlists = std::move(*read);
        if (trashed != m_trashed) {
          std::erase_if(m_playlists, [](const MusicPlaylist& list) {
            std::error_code ec;
            return !fs::exists(list.file, ec);
          });
        }
        for (Pending& later : m_pending) {
          if (!landed.file.empty() && changed->has_value() && later.file == landed.file) {
            later.file = **changed;
          }
          show(later);
        }
        if (m_search != nullptr) {
          m_search->setPlaylists(m_playlists);
        }
        done(std::move(*changed));
      }
  );
}

void MusicLibrary::changeEntries(const fs::path& file, std::function<void(Entries&)> apply,
                                 std::function<bool(const fs::path& file)> write, PlaylistDone done) {
  changePlaylists(
      {.file = file, .apply = std::move(apply), .stands = m_stands},
      [file, write = std::move(write), stands = m_stands, renamed = m_renamed]() -> std::optional<fs::path> {
        if (*stands && write(nowAt(*renamed, file))) {
          return file;
        }
        *stands = false;
        return std::nullopt;
      },
      [done = std::move(done)](const std::optional<fs::path>& changed) { done(changed.has_value()); }
  );
}

void MusicLibrary::createPlaylist(const std::string& name, const std::vector<fs::path>& songs, PlaylistFile done) {
  changePlaylists(
      {},
      [stem = playlistFileName(name), folder = playlistFolder(),
       entries = entriesOf(m_tracks, songs)]() -> std::optional<fs::path> {
        if (stem.empty()) {
          return std::nullopt;
        }
        std::vector<std::string> taken;
        for (const MusicPlaylist& list : readPlaylists(folder)) {
          taken.push_back(list.name);
        }
        fs::path file = folder / (freeName(stem, taken) + ".m3u8");
        if (!writePlaylist(file, withEntries({}, entries, folder), std::nullopt)) {
          kLog.warn("cannot write {}", file.string());
          return std::nullopt;
        }
        kLog.info("playlist {}: {} songs added", Private{file.stem().string()}, entries.size());
        return file;
      },
      std::move(done)
  );
}

void MusicLibrary::addToPlaylist(const fs::path& file, const std::vector<fs::path>& songs, PlaylistDone done) {
  changeEntries(
      file,
      [songs](Entries& shown) {
        for (const fs::path& song : songs) {
          // As withEntries writes it and readPlaylist reads it back.
          if (!song.empty() && !song.native().contains('\n') && !song.native().contains('\r')) {
            shown.push_back(song.is_absolute() ? song.lexically_normal() : song);
          }
        }
      },
      [entries = entriesOf(m_tracks, songs)](const fs::path& list) {
        std::error_code ec;
        const fs::path target = fs::canonical(list, ec); // a link stays a link
        const auto text = ec ? std::nullopt : readWhole(target);
        if (!text.has_value() || !writePlaylist(target, withEntries(*text, entries, target.parent_path()), text)) {
          kLog.warn("cannot add to {}", list.string());
          return false;
        }
        kLog.info("playlist {}: {} songs added", Private{list.stem().string()}, entries.size());
        return true;
      },
      std::move(done)
  );
}

void MusicLibrary::removeFromPlaylist(const fs::path& file, std::size_t index, const fs::path& song, PlaylistDone done) {
  const Seen entry = seenAt(entriesShown(file), index, song);
  changeEntries(
      file,
      [entry](Entries& shown) {
        if (const auto at = placeOf(shown, entry)) {
          shown.erase(shown.begin() + static_cast<std::ptrdiff_t>(*at));
        }
      },
      [entry](const fs::path& list) {
        std::error_code ec;
        const fs::path target = fs::canonical(list, ec);
        const auto text = ec ? std::nullopt : readWhole(target);
        if (text.has_value()) {
          const auto at = placeOf(readPlaylist(list).entries, entry);
          if (!at.has_value()) {
            return true; // another program took it out
          }
          if (const auto rest = withoutEntry(*text, *at); rest.has_value() && writePlaylist(target, *rest, text)) {
            kLog.info("playlist {}: entry {} removed", Private{list.stem().string()}, *at + 1);
            return true;
          }
        }
        kLog.warn("cannot take a song out of {}", list.string());
        return false;
      },
      std::move(done)
  );
}

void MusicLibrary::moveInPlaylist(const fs::path& file, std::size_t from, std::size_t to, const fs::path& song,
                                  PlaylistDone done) {
  const Entries seen = entriesShown(file);
  const Seen entry = seenAt(seen, from, song);
  // The entry it goes before; none at the end.
  const std::optional<Seen> next = to < seen.size() ? std::optional(seenAt(seen, to, seen[to])) : std::nullopt;
  const auto before = [next, to](const Entries& now) {
    const std::size_t end = std::min(to, now.size());
    return next.has_value() ? placeOf(now, *next).value_or(end) : end;
  };
  changeEntries(
      file,
      [entry, before](Entries& shown) {
        if (const auto at = placeOf(shown, entry)) {
          const std::size_t place = before(shown);
          const fs::path moved = shown[*at];
          shown.erase(shown.begin() + static_cast<std::ptrdiff_t>(*at));
          shown.insert(shown.begin() + static_cast<std::ptrdiff_t>(place > *at ? place - 1 : place), moved);
        }
      },
      [entry, before](const fs::path& list) {
        std::error_code ec;
        const fs::path target = fs::canonical(list, ec);
        const auto text = ec ? std::nullopt : readWhole(target);
        if (text.has_value()) {
          const Entries now = readPlaylist(list).entries;
          const auto at = placeOf(now, entry);
          if (!at.has_value()) {
            return true; // another program took it out
          }
          const std::size_t place = before(now);
          if (const auto moved = withEntryMoved(*text, *at, place); moved.has_value() && writePlaylist(target, *moved, text)) {
            kLog.info("playlist {}: entry {} moved before {}", Private{list.stem().string()}, *at + 1, place + 1);
            return true;
          }
        }
        kLog.warn("cannot move a song of {}", list.string());
        return false;
      },
      std::move(done)
  );
}

void MusicLibrary::renamePlaylist(const fs::path& file, const std::string& name, PlaylistFile done) {
  changePlaylists(
      {.file = file},
      [file = file, stem = playlistFileName(name), folder = playlistFolder(), renamed = m_renamed]() mutable
          -> std::optional<fs::path> {
        file = nowAt(*renamed, file); // a rename queued before this one moved it
        if (stem.empty()) {
          return file;
        }
        std::vector<std::string> taken;
        for (const MusicPlaylist& list : readPlaylists(folder)) {
          if (list.file != file) {
            taken.push_back(list.name);
          }
        }
        fs::path target = file.parent_path() / (freeName(stem, taken) + file.extension().string());
        if (target == file) {
          return target;
        }
        std::error_code ec;
        if (fs::exists(fs::symlink_status(target, ec))) {
          kLog.warn("cannot rename {}: {} is there", file.string(), target.string());
          return std::nullopt;
        }
        fs::rename(file, target, ec);
        if (ec) {
          kLog.warn("cannot rename {}: {}", file.string(), ec.message());
          return std::nullopt;
        }
        if (!andromeda::syncPublishedPath(target.parent_path())) {
          fs::rename(target, file, ec);
          kLog.warn("cannot keep the new name of {}", file.string());
          return std::nullopt;
        }
        (*renamed)[file] = target;
        renamed->erase(target);
        kLog.info("playlist {} is now {}", Private{file.stem().string()}, Private{target.stem().string()});
        return target;
      },
      std::move(done)
  );
}

bool MusicLibrary::trashPlaylist(const fs::path& file) {
  GFile* handle = g_file_new_for_path(file.c_str());
  GError* error = nullptr;
  const bool moved = g_file_trash(handle, nullptr, &error) != FALSE;
  g_object_unref(handle);
  if (!moved) {
    kLog.warn("cannot move {} to the trash: {}", file.string(), error != nullptr ? error->message : "?");
    g_clear_error(&error);
    return false;
  }
  kLog.info("playlist {} is in the trash", Private{file.stem().string()});
  ++m_playlistEdits;
  ++m_trashed;
  if (m_pending.empty()) {
    reloadPlaylists();
  } else {
    // The disk can hold a part of the changes on their way: their own reads replace the lists.
    std::erase_if(m_playlists, [&file](const MusicPlaylist& list) { return list.file == file; });
    if (m_search != nullptr) {
      m_search->setPlaylists(m_playlists);
    }
  }
  return true;
}

LibraryHits MusicLibrary::search(std::string_view query) const {
  if (m_search == nullptr) {
    return {};
  }
  LibraryHits hits = m_search->find(query);
  kLog.debug("search \"{}\": {} songs, {} albums, {} artists, {} playlists", Private{query}, hits.songs.size(), hits.albums.size(),
             hits.artists.size(), hits.playlists.size());
  return hits;
}

void MusicLibrary::writeCache(const std::vector<MusicTrack>& tracks, const std::vector<MusicTrack>& unshown) const {
  nlohmann::json cache{{"version", kCacheVersion}, {"tracks", nlohmann::json::array()}};
  for (const auto* list : {&tracks, &unshown}) {
    for (const MusicTrack& t : *list) {
      cache["tracks"].push_back(toJson(t));
    }
  }
  // A path that is not UTF-8 is stored damaged, so its file is read again next time.
  if (!andromeda::writeFileReplacing(m_cacheFile,
                                     cache.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace))) {
    kLog.warn("cannot write {}", m_cacheFile.string());
  }
}

void MusicLibrary::scan(std::function<void()> done, std::function<void()> finished) {
  if (m_scanning.exchange(true)) {
    return;
  }
  // Start from the previous result (or the cache) so unchanged files are not opened again.
  std::vector<MusicTrack> previous = m_tracks;
  previous.insert(previous.end(), m_unshown.begin(), m_unshown.end());
  m_worker = std::jthread([this, previous = std::move(previous), found = m_found, done = std::move(done),
                           finished = std::move(finished), edits = m_playlistEdits,
                           alive = std::weak_ptr<bool>(m_alive)](std::stop_token stop) mutable {
    std::unordered_map<std::string, MusicTrack> known;
    if (previous.empty()) {
      std::ifstream in(m_cacheFile);
      const nlohmann::json cache = nlohmann::json::parse(in, nullptr, false);
      // A damaged or foreign cache only costs a full rescan.
      try {
        if (cache.is_object() && cache.value("version", 0) == kCacheVersion && cache.contains("tracks")
            && cache.at("tracks").is_array()) {
          for (const auto& j : cache.at("tracks")) {
            MusicTrack t = fromJson(j);
            known.emplace(t.path.string(), std::move(t));
          }
        }
      } catch (const nlohmann::json::exception& e) {
        kLog.warn("library cache ignored: {}", e.what());
        known.clear();
      }
    } else {
      for (MusicTrack& t : previous) {
        known.emplace(t.path.string(), std::move(t));
      }
    }

    auto result = std::make_shared<Result>();
    std::size_t opened = 0;
    bool dated = false; // a cache from before songs had the day they came
    SeenFiles seen;
    // What is known of a file, or its tags; `given`: outside of the Music folder.
    const auto take = [&](const fs::path& path, std::int64_t mtime, bool given) {
      const auto k = known.find(path.string());
      // A song with other tags is the one it was: only a new file is new.
      const std::int64_t added = k != known.end() && k->second.addedNs != 0 ? k->second.addedNs : addedOf(path);
      MusicTrack track;
      if (k != known.end() && k->second.mtimeNs == mtime) {
        dated = dated || k->second.addedNs != added;
        track = std::move(k->second);
      } else {
        ++opened;
        int channels = 0;
        const bool read = readTags(path, track, &stop, given ? &channels : nullptr);
        track.song = read && (!given || found_media::isSong(track, channels));
        track.path = path;
        track.mtimeNs = mtime;
      }
      if (k != known.end()) {
        known.erase(k);
      }
      track.addedNs = added;
      (track.song ? result->tracks : result->unshown).push_back(std::move(track));
    };
    std::error_code ec;
    // Own walk: a folder that fails to read (EIO on a network mount) is skipped, not the rest of the library.
    std::vector<fs::path> pending{m_root};
    while (!pending.empty() && !stop.stop_requested()) {
      const fs::path dir = std::move(pending.back());
      pending.pop_back();
      for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
           !ec && it != end && !stop.stop_requested(); it.increment(ec)) {
        const fs::path& path = it->path();
        std::error_code typeError;
        if (it->is_directory(typeError) && !it->is_symlink(typeError)) {
          pending.push_back(path);
          result->folders.push_back(path);
          continue;
        }
        if (!it->is_regular_file(typeError) || !hasAudioExtension(path)) {
          continue;
        }
        struct stat st {};
        if (::stat(path.c_str(), &st) == 0) {
          seen.add(path, st.st_size);
          take(path, sys::mtimeNs(st), false);
        }
      }
      if (ec) {
        kLog.warn("library: skipped {}: {}", dir.string(), ec.message());
        ec.clear();
      }
    }
    for (const FoundFile& file : found_media::outside(*found, m_root)) {
      if (stop.stop_requested()) {
        break;
      }
      if (hasAudioExtension(file.path) && !found_media::isRecording(file.path) && seen.add(file.path, file.size)) {
        take(file.path, file.mtimeNs, true);
      }
    }
    // A stopped scan (quit) is partial: it must not replace the cache or the model.
    if (stop.stop_requested()) {
      return;
    }
    // Left are the files that are gone, and those on a drive that is gone.
    std::size_t gone = 0;
    for (auto& [path, track] : known) {
      if (found_media::away(*found, track.path) && !track.path.native().starts_with(m_root.native() + "/")) {
        result->unshown.push_back(std::move(track));
      } else {
        ++gone;
      }
    }
    std::ranges::sort(result->tracks, {}, &MusicTrack::path);
    result->albums = groupAlbums(result->tracks);
    result->songs = songOrder(result->tracks, result->albums);
    for (MusicAlbum& album : result->albums) {
      if (stop.stop_requested()) {
        return;
      }
      findArt(album, result->tracks, m_cacheFile.parent_path() / "art", &stop);
    }
    result->lookup = lookup(result->tracks, result->albums);
    result->playlists = readPlaylists(m_root / "Playlists");
    result->search = std::make_unique<LibrarySearch>(result->tracks, result->albums, result->songs, result->playlists);

    if (opened != 0 || gone != 0 || dated) {
      writeCache(result->tracks, result->unshown);
    }
    kLog.debug("scan read {} files", opened);

    DeferredCall::callLater([this, alive, result, edits, done = std::move(done), finished = std::move(finished)] {
      if (alive.expired()) {
        return;
      }
      m_folders = std::move(result->folders);
      m_unshown = std::move(result->unshown);
      m_scanning = false;
      if (finished) {
        finished();
      }
      const auto sameFile = [](const MusicTrack& a, const MusicTrack& b) { return a.mtimeNs == b.mtimeNs && a.path == b.path; };
      // Changes on their way replace the lists with their own reads; the scan's can hold a part of them.
      const bool changing = !m_pending.empty();
      if (changing) {
        result->playlists = m_playlists;
      }
      if (std::exchange(m_scanned, true) && std::ranges::equal(result->tracks, m_tracks, sameFile) && result->playlists == m_playlists
          && std::ranges::equal(result->albums, m_albums, {}, &MusicAlbum::art, &MusicAlbum::art)) {
        return;
      }
      m_lookup = std::move(result->lookup); // its views stay good: a moved vector keeps its elements where they are
      m_tracks = std::move(result->tracks);
      m_albums = std::move(result->albums);
      m_songs = std::move(result->songs);
      m_playlists = std::move(result->playlists);
      m_search = std::move(result->search);
      if (changing) {
        m_search->setPlaylists(m_playlists);
      } else if (edits != m_playlistEdits) {
        reloadPlaylists();
      }
      kLog.info("library: {} albums, {} tracks, {} playlists", m_albums.size(), m_tracks.size(), m_playlists.size());
      if (done) {
        done();
      }
    });
  });
}
