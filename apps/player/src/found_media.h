#pragma once

#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct MusicTrack;

struct FoundFile {
  std::filesystem::path path;
  std::int64_t mtimeNs = 0;
  std::int64_t size = 0;
};

// The songs or videos that the file index knows of on the whole computer, what Player shows besides its own folder.
struct FoundMedia {
  std::vector<FoundFile> files;
  std::vector<std::filesystem::path> roots; // the home folder, then the drives that are there now
};

// The files already in a list, to leave out a second copy: a song that was downloaded and then copied to Music.
class SeenFiles {
public:
  // False when a file of the same name and size was there before.
  bool add(const std::filesystem::path& path, std::int64_t size) { return m_seen.emplace(path.filename().native(), size).second; }

private:
  std::set<std::pair<std::string, std::int64_t>> m_seen;
};

namespace found_media {

  // The files outside of `folder`, which is read by itself and may be a link: the home folder's first, each in the order
  // of the paths.
  [[nodiscard]] std::vector<FoundFile> outside(const FoundMedia& found, const std::filesystem::path& folder);
  // A drive with this file on it is not there now, or the index is off: what is known of the file is still good.
  [[nodiscard]] bool away(const FoundMedia& found, const std::filesystem::path& path);

  // A voice message or a recording, by its name or its folder.
  [[nodiscard]] bool isRecording(const std::filesystem::path& path);
  // Of what is outside of the Music folder: a song and not a sound. `channels` 0: not known.
  [[nodiscard]] bool isSong(const MusicTrack& track, int channels);

  // The short sample that comes with a film.
  [[nodiscard]] bool isSample(const std::filesystem::path& path);
  // The seconds around a photo that a phone keeps in a video next to it. Looks for the photo on the disk.
  [[nodiscard]] bool isOfPhoto(const std::filesystem::path& path);

} // namespace found_media
