#include "found_media.h"

#include "music_library.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <iterator>
#include <system_error>

namespace fs = std::filesystem;

namespace {
  std::string lower(std::string text) {
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
  }

  bool below(const fs::path& path, const fs::path& folder) {
    const std::string& top = folder.native();
    return path.native().starts_with(top) && (top.ends_with('/') || path.native().substr(top.size()).starts_with('/'));
  }
} // namespace

namespace found_media {

  std::vector<FoundFile> outside(const FoundMedia& found, const fs::path& folder) {
    std::error_code ec;
    const fs::path real = fs::canonical(folder, ec);
    std::vector<FoundFile> out;
    std::ranges::copy_if(found.files, std::back_inserter(out), [&](const FoundFile& file) {
      return !below(file.path, folder) && (real.empty() || !below(file.path, real));
    });
    const auto away = [&](const FoundFile& file) { return found.roots.empty() || !below(file.path, found.roots.front()); };
    std::ranges::sort(out, {}, [&](const FoundFile& file) { return std::pair<bool, const std::string&>(away(file), file.path.native()); });
    return out;
  }

  bool away(const FoundMedia& found, const fs::path& path) {
    return std::ranges::none_of(found.roots, [&](const fs::path& root) { return below(path, root); });
  }

  bool isRecording(const fs::path& path) {
    static constexpr std::array<std::string_view, 7> kFolders{
        "recordings", "voice recorder", "voice memos", "voice notes", "voice messages", "call recordings", "sound recordings",
    };
    // WhatsApp's names for voice messages, on the phone and when they are saved on a computer.
    static constexpr std::array<std::string_view, 4> kNames{"ptt-", "whatsapp ptt ", "whatsapp audio ", "voice message"};
    const std::string name = lower(path.filename().string());
    return std::ranges::any_of(kNames, [&](std::string_view start) { return name.starts_with(start); })
        || std::ranges::any_of(path.parent_path(), [&](const fs::path& part) { return std::ranges::contains(kFolders, lower(part.string())); });
  }

  bool isSong(const MusicTrack& track, int channels) {
    // Somebody named the artist or the album; a jingle can have a name too.
    constexpr double kShortestNamed = 20.0;
    // Without a name a song is told by its length and by its two channels: a phone records a voice with one.
    constexpr double kShortestUnnamed = 60.0;
    if (!track.artist.empty() || !track.album.empty()) {
      return track.duration <= 0.0 || track.duration >= kShortestNamed;
    }
    return track.duration >= kShortestUnnamed && channels != 1;
  }

  bool isSample(const fs::path& path) {
    const std::string name = lower(path.stem().string());
    return name == "sample" || name.ends_with("-sample") || name.ends_with(".sample");
  }

  bool isOfPhoto(const fs::path& path) {
    const std::string extension = lower(path.extension().string());
    if (extension != ".mov" && extension != ".mp4") {
      return false;
    }
    return std::ranges::any_of(std::array{".HEIC", ".heic", ".JPG", ".jpg", ".JPEG", ".jpeg"}, [&](const char* photo) {
      std::error_code ec;
      return fs::is_regular_file(fs::path(path).replace_extension(photo), ec);
    });
  }

} // namespace found_media
