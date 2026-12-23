#pragma once

#include <filesystem>
#include <vector>

namespace andromeda::index {

  // What "This PC" covers: the home folder, then each folder directly below `top` ("/") and below its mnt and media
  // that this user owns and that lies on a local drive. A folder inside another one on the same drive is left out: its
  // files are found there.
  [[nodiscard]] std::vector<std::filesystem::path> searchRoots(const std::filesystem::path& home,
                                                               const std::filesystem::path& top = "/");

} // namespace andromeda::index
