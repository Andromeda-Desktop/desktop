// The library's album order, the length of an MP3 file that does not state it, and the saving of playlists.
#include "music_library.h"

#include "core/deferred_call.h"
#include "protocols/async_file_writer.h"

#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <latch>
#include <memory>
#include <optional>
#include <print>
#include <string>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>
#include <vector>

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

  std::string readFile(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
  }

  // The answer of a playlist change, which comes back on the loop.
  template <typename T> T awaited(const std::optional<T>& answer) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!answer.has_value() && std::chrono::steady_clock::now() < deadline) {
      DeferredCall::drainWakeFd();
      for (auto& call : DeferredCall::takePending()) {
        call();
      }
      std::this_thread::yield();
    }
    check(answer.has_value(), "a playlist change does not answer");
    return answer.value_or(T{});
  }

  using Songs = std::vector<std::filesystem::path>;

  // Holds the file writer until the answer is called: what is asked meanwhile waits behind.
  std::function<void()> holdWrites() {
    const auto gate = std::make_shared<std::latch>(1);
    andromeda::runFileOpAsync([gate] {
      gate->wait();
      return true;
    });
    return [gate] { gate->count_down(); };
  }

  // A list of `songs` as the pages show it, with what a click on the `nth` `song` of it names.
  struct Shown {
    MusicLibrary& library;
    std::string name;
    std::filesystem::path file;

    [[nodiscard]] Songs entries() const {
      const MusicPlaylist* list = library.findPlaylist(name);
      return list != nullptr ? list->entries : Songs{};
    }
    [[nodiscard]] std::size_t at(const std::filesystem::path& song, int nth = 0) const {
      const Songs now = entries();
      for (std::size_t i = 0; i < now.size(); ++i) {
        if (now[i] == song && nth-- == 0) {
          return i;
        }
      }
      check(false, name + " does not show " + song.filename().string());
      return now.size();
    }
    void remove(const std::filesystem::path& song, std::optional<bool>& done, int nth = 0) const {
      library.removeFromPlaylist(file, at(song, nth), song, [&done](bool ok) { done = ok; });
    }
    void move(const std::filesystem::path& song, std::size_t to, std::optional<bool>& done) const {
      library.moveInPlaylist(file, at(song), to, song, [&done](bool ok) { done = ok; });
    }
  };

  Shown listOf(MusicLibrary& library, const std::string& name, const Songs& songs) {
    std::optional<std::optional<std::filesystem::path>> created;
    library.createPlaylist(name, songs, [&](std::optional<std::filesystem::path> file) { created = std::move(file); });
    return {.library = library, .name = name, .file = awaited(created).value_or(std::filesystem::path{})};
  }

  // Changes asked while earlier ones are still on their way land on the entries that were clicked.
  void queuedChanges(MusicLibrary& library, const std::filesystem::path& root) {
    const auto a = root / "a.mp3";
    const auto b = root / "b.mp3";
    const auto c = root / "c.mp3";
    const auto d = root / "d.mp3";
    const auto onDisk = [](const Shown& list) {
      std::ifstream in(list.file);
      Songs out;
      for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.front() != '#') {
          out.push_back((list.file.parent_path() / line).lexically_normal());
        }
      }
      return out;
    };
    const auto holds = [&](const Shown& list, const Songs& songs, const std::string& what) {
      check(onDisk(list) == songs, what + ": the file");
      check(list.entries() == songs, what + ": the list on screen");
    };

    {
      const Shown list = listOf(library, "Twice", {a, b, c});
      std::optional<bool> first;
      std::optional<bool> second;
      const auto release = holdWrites();
      list.remove(a, first);
      check(list.entries() == Songs{b, c}, "a song taken out leaves the list at once");
      list.remove(b, second);
      release();
      check(awaited(first) && awaited(second), "two removals are saved");
      holds(list, {c}, "two removals in a row");
    }
    {
      const Shown list = listOf(library, "Then", {a, b, c, d});
      std::optional<bool> first;
      std::optional<bool> second;
      const auto release = holdWrites();
      list.remove(a, first);
      list.move(d, list.at(b), second);
      release();
      check(awaited(first) && awaited(second), "a removal and a move are saved");
      holds(list, {d, b, c}, "a move behind a removal");
    }
    {
      const Shown list = listOf(library, "Same", {a, b, a});
      std::optional<bool> first;
      std::optional<bool> second;
      const auto release = holdWrites();
      list.remove(a, first);
      list.remove(a, second);
      release();
      check(awaited(first) && awaited(second), "both copies of a song are taken out");
      holds(list, {b}, "a song that is in the list twice");
    }
    {
      const Shown list = listOf(library, "Second", {a, b, a});
      std::optional<bool> done;
      list.remove(a, done, 1);
      check(awaited(done), "the second copy is taken out");
      holds(list, {a, b}, "the second of two copies");
    }
    {
      const Shown list = listOf(library, "Theirs", {a, b});
      // Another program takes b out and puts c in.
      std::ofstream(list.file) << "../a.mp3\n../c.mp3\n";
      std::optional<bool> gone;
      list.remove(b, gone);
      check(awaited(gone), "an entry that is gone is no failure");
      holds(list, {a, c}, "a list that another program changed");
    }
    {
      const Shown list = listOf(library, "Full", {a, b});
      const std::string kept = readFile(list.file);
      rlimit limit{};
      getrlimit(RLIMIT_FSIZE, &limit);
      const rlimit full{.rlim_cur = kept.size(), .rlim_max = limit.rlim_max};
      std::optional<bool> added;
      std::optional<bool> behind;
      const auto release = holdWrites();
      library.addToPlaylist(list.file, {c}, [&](bool ok) { added = ok; });
      list.remove(a, behind);
      setrlimit(RLIMIT_FSIZE, &full);
      release();
      const bool first = awaited(added);
      const bool second = awaited(behind);
      setrlimit(RLIMIT_FSIZE, &limit);
      check(!first && !second, "a change behind one that cannot be saved is dropped and says so");
      check(readFile(list.file) == kept, "the file stays as it was");
      holds(list, {a, b}, "after a failed save");
    }
  }

  void playlists() {
    // Not the temporary folder: a write to memory never counts as one that blocks a loop.
    const auto root = std::filesystem::path("/var/tmp") / std::format("music-library-{}", getpid());
    MusicLibrary library(root, root / "cache.json");
    const andromeda::LoopThreadScope loop;
    const auto blocking = andromeda::blockingLoopWrites();

    using File = std::optional<std::filesystem::path>;
    std::optional<File> created;
    library.createPlaylist("Mix", {root / "a.mp3"}, [&](File file) { created = std::move(file); });
    const File list = awaited(created);
    check(list.has_value() && readFile(*list).contains("a.mp3"), "a new playlist holds its song");
    if (!list.has_value()) {
      return;
    }

    std::optional<bool> added;
    library.addToPlaylist(*list, {root / "b.mp3"}, [&](bool ok) { added = ok; });
    check(awaited(added) && library.findPlaylist("Mix") != nullptr && library.findPlaylist("Mix")->entries.size() == 2,
          "a song is added");

    const std::string kept = readFile(*list);

    // A write past the size limit fails like one to a full disk.
    std::signal(SIGXFSZ, SIG_IGN);
    rlimit limit{};
    getrlimit(RLIMIT_FSIZE, &limit);
    const rlimit full{.rlim_cur = kept.size(), .rlim_max = limit.rlim_max};
    setrlimit(RLIMIT_FSIZE, &full);
    std::optional<bool> refused;
    library.addToPlaylist(*list, {root / "c.mp3"}, [&](bool ok) { refused = ok; });
    const bool saved = awaited(refused);
    setrlimit(RLIMIT_FSIZE, &limit);
    check(!saved, "a playlist that cannot be saved says so");
    check(readFile(*list) == kept, "and the old one stays");

    std::optional<bool> moved;
    library.moveInPlaylist(*list, 1, 0, root / "b.mp3", [&](bool ok) { moved = ok; });
    check(awaited(moved) && library.findPlaylist("Mix")->entries.front() == root / "b.mp3", "a song is moved");

    std::optional<bool> removed;
    library.removeFromPlaylist(*list, 0, root / "b.mp3", [&](bool ok) { removed = ok; });
    check(awaited(removed) && library.findPlaylist("Mix")->entries.size() == 1, "a song is taken out");

    std::optional<File> renamed;
    library.renamePlaylist(*list, "Other", [&](File file) { renamed = std::move(file); });
    check(awaited(renamed) == File(list->parent_path() / "Other.m3u8") && library.findPlaylist("Other") != nullptr,
          "a playlist is renamed");

    queuedChanges(library, root);

    check(andromeda::blockingLoopWrites() == blocking, "no playlist change writes on the loop");
    std::filesystem::remove_all(root);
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
  playlists();
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
