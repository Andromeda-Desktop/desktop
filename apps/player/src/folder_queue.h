#pragma once

#include <filesystem>
#include <string>
#include <vector>

// The other videos of an opened video's folder, in the order Files shows them ("Part 2" before "Part 10").
struct FolderQueue {
  static constexpr std::size_t kMostBefore = 100;
  static constexpr std::size_t kMostAfter = 200;

  std::vector<std::string> before;
  std::vector<std::string> after;

  [[nodiscard]] bool empty() const { return before.empty() && after.empty(); }

  [[nodiscard]] static bool hasVideoExtension(const std::filesystem::path& path);
  // Reads the folder: call it off the UI thread. Empty for a path that is not a video in a readable folder.
  [[nodiscard]] static FolderQueue around(const std::filesystem::path& path);
};
