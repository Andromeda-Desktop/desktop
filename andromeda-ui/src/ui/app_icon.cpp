#include "ui/app_icon.h"

#include "system/icon_resolver.h"
#include "ui/letter_icon.h"

#include <filesystem>
#include <gio/gdesktopappinfo.h>
#include <gio/gio.h>
#include <mutex>

namespace fs = std::filesystem;

std::string iconFileFor(const std::string& icon) {
  if (icon.empty()) {
    return {};
  }
  if (icon.starts_with('/')) {
    std::error_code ec;
    return fs::exists(icon, ec) ? icon : std::string();
  }
  // The user's icon theme and its parents, then hicolor and pixmaps; sized for a 48 px row at 2x.
  static constexpr int kTargetSize = 96;
  static std::mutex mutex;
  static IconResolver resolver(true);
  std::scoped_lock lock(mutex);
  return resolver.resolve(icon, kTargetSize);
}

namespace {

  std::string ownIconFile(GAppInfo* info) {
    GIcon* icon = g_app_info_get_icon(info);
    if (icon == nullptr) {
      return {};
    }
    if (G_IS_FILE_ICON(icon)) {
      gchar* path = g_file_get_path(g_file_icon_get_file(G_FILE_ICON(icon)));
      std::string out = path != nullptr ? path : "";
      g_free(path);
      return out;
    }
    if (G_IS_THEMED_ICON(icon)) {
      for (const gchar* const* name = g_themed_icon_get_names(G_THEMED_ICON(icon)); name != nullptr && *name != nullptr;
           ++name) {
        if (std::string file = iconFileFor(*name); !file.empty()) {
          return file;
        }
      }
    }
    return {};
  }

} // namespace

std::string appInfoIconFile(GAppInfo* info) {
  std::string file = ownIconFile(info);
  if (file.empty()) {
    const char* name = g_app_info_get_display_name(info);
    file = letter_icon::source(name != nullptr ? name : "");
  }
  return file;
}

std::string appIconFile(const std::string& appId) {
  if (appId.empty()) {
    return {};
  }
  GDesktopAppInfo* info = g_desktop_app_info_new((appId + ".desktop").c_str());
  if (info == nullptr) {
    return iconFileFor(appId);
  }
  std::string file = appInfoIconFile(G_APP_INFO(info));
  g_object_unref(info);
  return file;
}
