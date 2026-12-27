#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Playlists are plain .m3u8 files, so another player can read them and a change here keeps what another player wrote:
// comments and lines stay as they are.
struct PlaylistEntry {
  std::filesystem::path path;
  std::string artist;
  std::string title;
  double duration = 0.0; // seconds
};

// The text of `folder`'s playlist file with the entries at its end, relative to the folder when they are near it.
[[nodiscard]] std::string withEntries(std::string text, const std::vector<PlaylistEntry>& entries, const std::filesystem::path& folder);
// The text without its entry at `index` and the comments that belong to it; nullopt when there is none.
[[nodiscard]] std::optional<std::string> withoutEntry(std::string_view text, std::size_t index);
// The text with its entry at `from` before the one at `to` (one past the last: at the end), its comments with it; nullopt
// when there is no such entry.
[[nodiscard]] std::optional<std::string> withEntryMoved(std::string_view text, std::size_t from, std::size_t to);
// A file name for a playlist: what a name cannot hold becomes a dash; empty when nothing is left.
[[nodiscard]] std::string playlistFileName(std::string_view name);
// `name`, else "name 2", "name 3" and so on: the first that `taken` does not hold, letter case aside.
[[nodiscard]] std::string freeName(const std::string& name, const std::vector<std::string>& taken);
