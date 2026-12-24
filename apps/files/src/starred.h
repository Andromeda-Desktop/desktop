#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

// Starred files and folders (GNOME Files' Starred, Ctrl+D): $XDG_DATA_HOME/andromeda/files/starred.json, a list of
// absolute paths, newest first. A JSON list instead of an xattr, so it works on every file system and on mounts.
// The sidebar pins (Add to Sidebar) use the same store in pins.json.
class Starred {
public:
  explicit Starred(std::string file = "starred.json");

  [[nodiscard]] const std::vector<std::filesystem::path>& paths() const noexcept { return m_paths; }
  [[nodiscard]] bool contains(const std::filesystem::path& path) const;
  // Stars every path when one of them is not starred, else unstars them all; true = they are starred now.
  bool toggle(const std::vector<std::filesystem::path>& paths);
  // Follows the moves and renames of one finished job, all at once: a swap (a -> b, b -> a) maps each path through
  // the original names. Missing paths stay: they may be on a drive that is not mounted now.
  void moved(const std::vector<std::pair<std::filesystem::path, std::filesystem::path>>& moves);
  // Moves path to just before (or after) target; hidden entries between them keep their slots.
  // Adds paths, or moves the ones held already, before (or after) target; an empty target = at the end.
  void put(const std::vector<std::filesystem::path>& paths, const std::filesystem::path& target, bool after);
  void moveNear(const std::filesystem::path& path, const std::filesystem::path& target, bool after);

  [[nodiscard]] std::filesystem::path storePath() const;

private:
  void save() const;

  std::string m_file;
  std::vector<std::filesystem::path> m_paths;
};
