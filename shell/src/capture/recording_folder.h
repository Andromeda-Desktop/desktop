#pragma once

#include <filesystem>
#include <glib.h>

namespace recording {
  // Where recordings are saved: the user's Videos folder.
  [[nodiscard]] inline std::filesystem::path folder() {
    const char* videos = g_get_user_special_dir(G_USER_DIRECTORY_VIDEOS);
    return videos != nullptr ? std::filesystem::path(videos) : std::filesystem::path(g_get_home_dir()) / "Videos";
  }
}
