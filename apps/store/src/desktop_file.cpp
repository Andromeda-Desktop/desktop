#include "desktop_file.h"

#include <filesystem>

GDesktopAppInfo* desktopFile(const std::string& id) {
  const std::string name = id + ".desktop";
  if (GDesktopAppInfo* info = g_desktop_app_info_new(name.c_str())) {
    return info;
  }
  const std::filesystem::path mine = std::filesystem::path(g_get_user_data_dir()) / "flatpak";
  for (const auto& root : {mine, std::filesystem::path("/var/lib/flatpak")}) {
    const std::string file = (root / "exports/share/applications" / name).string();
    if (GDesktopAppInfo* info = g_desktop_app_info_new_from_filename(file.c_str())) {
      return info;
    }
  }
  return nullptr;
}
