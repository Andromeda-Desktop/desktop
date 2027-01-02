#include "android_places.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <string_view>
#include <sys/xattr.h>
#include <system_error>

namespace fs = std::filesystem;

namespace {
  std::string attribute(const fs::path& path, const char* name) {
    std::array<char, 256> value{};
    const ssize_t size = ::getxattr(path.c_str(), name, value.data(), value.size());
    return size > 0 ? std::string(value.data(), static_cast<std::size_t>(size)) : std::string();
  }
} // namespace

fs::path androidPlacesFolder() {
  const char* runtime = std::getenv("XDG_RUNTIME_DIR");
  return runtime != nullptr && *runtime == '/' ? fs::path(runtime) / "droiduin-documents" : fs::path();
}

std::vector<AndroidPlace> readAndroidPlaces(const fs::path& folder) {
  std::vector<AndroidPlace> places;
  std::error_code failed;
  if (folder.empty()) {
    return places;
  }
  for (auto it = fs::directory_iterator(folder, failed); !failed && it != fs::directory_iterator(); it.increment(failed)) {
    AndroidPlace place{.name = it->path().filename().string(), .package = attribute(it->path(), "user.droiduin.package"),
                       .path = it->path(), .roots = {}, .icon = {}};
    if (place.package.empty()) {
      continue;
    }
    const std::string roots = attribute(it->path(), "user.droiduin.roots");
    int count = 0;
    if (const auto [end, error] = std::from_chars(roots.data(), roots.data() + roots.size(), count);
        error == std::errc() && end == roots.data() + roots.size()) {
      place.roots = count;
    }
    places.push_back(std::move(place));
  }
  std::ranges::sort(places, {}, &AndroidPlace::name);
  return places;
}

const AndroidPlace* androidPlaceOf(const std::vector<AndroidPlace>& places, const fs::path& path) {
  const auto it = std::ranges::find_if(places, [&](const AndroidPlace& place) {
    const auto [end, rest] = std::ranges::mismatch(place.path, path);
    return end == place.path.end();
  });
  return it != places.end() ? &*it : nullptr;
}
