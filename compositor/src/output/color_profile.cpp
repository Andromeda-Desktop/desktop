#include "output/color_profile.h"

#include <andromedafx/render/color_profile.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <glib.h>
#include <vector>

namespace andromeda {

  namespace {
    // Measured display profiles are tens of kilobytes; the largest table profiles a few megabytes.
    constexpr std::uintmax_t kMaxProfileSize = 16U * 1024U * 1024U;

    constexpr std::size_t kMaxProfileName = 256;

    std::vector<char> readProfile(const std::filesystem::path& path, std::string& error) {
      std::error_code code;
      const auto size = std::filesystem::is_regular_file(path, code) ? std::filesystem::file_size(path, code) : 0;
      if (code || size == 0) {
        error = std::format("{} cannot be read", path.string());
        return {};
      }
      if (size > kMaxProfileSize) {
        error = std::format("{} is too large for a color profile", path.string());
        return {};
      }
      std::vector<char> data(size);
      std::ifstream file(path, std::ios::binary);
      if (!file.read(data.data(), static_cast<std::streamsize>(data.size()))) {
        error = std::format("{} cannot be read", path.string());
        return {};
      }
      return data;
    }

    bool isUtf8(std::string_view text) {
      return g_utf8_validate(text.data(), static_cast<gssize>(text.size()), nullptr) != FALSE;
    }

    // The name inside a profile, or nothing when it is not text: old profiles hold accented names in any encoding. A
    // long name can end inside a character, which goes.
    std::string readableName(std::string name) {
      const char* end = nullptr;
      if (g_utf8_validate(name.data(), static_cast<gssize>(name.size()), &end) == FALSE) {
        const auto valid = static_cast<std::size_t>(end - name.data());
        name.resize(name.size() + 1 >= kMaxProfileName && name.size() - valid < 4 ? valid : 0);
      }
      return name;
    }
  } // namespace

  bool usablePrimaries(const wlr_color_primaries* primaries) {
    if (primaries == nullptr) {
      return false;
    }
    const auto cross = [](const wlr_color_cie1931_xy& a, const wlr_color_cie1931_xy& b, const wlr_color_cie1931_xy& p) {
      return ((b.x - a.x) * (p.y - a.y)) - ((b.y - a.y) * (p.x - a.x));
    };
    const std::array<float, 3> sides = {
        cross(primaries->red, primaries->green, primaries->white),
        cross(primaries->green, primaries->blue, primaries->white),
        cross(primaries->blue, primaries->red, primaries->white),
    };
    // Counter-clockwise in xy, with room on every side; sRGB's smallest value is 0.05.
    return primaries->white.y > 0.1F && sides[0] > 0.005F && sides[1] > 0.005F && sides[2] > 0.005F;
  }

  std::optional<ProfileFile> profileFile(std::string_view setting) {
    if (!setting.starts_with('/')) {
      return std::nullopt;
    }
    const std::filesystem::path path(setting);
    std::error_code code;
    ProfileFile file{.written = std::filesystem::last_write_time(path, code)};
    if (!code) {
      file.size = std::filesystem::file_size(path, code);
    }
    return code ? std::nullopt : std::optional(file);
  }

  ColorProfile loadColorProfile(std::string_view setting, const wlr_color_primaries* native) {
    ColorProfile profile{.setting = std::string(setting), .name = {}, .error = {}, .transform = nullptr};
    if (setting.empty()) {
      return profile;
    }
    if (setting == kNativeColorProfile) {
      if (!usablePrimaries(native)) {
        profile.error = "the display does not describe its colors";
        return profile;
      }
      profile.transform.reset(fx_color_transform_init_display_primaries(native));
      if (profile.transform == nullptr) {
        profile.error = "the display's description of its colors cannot be used";
      }
      return profile;
    }
    // displays.toml and the desktop's answers hold UTF-8 only.
    if (!isUtf8(setting)) {
      profile.setting.clear();
      profile.error = "the profile's file name has characters that cannot be read; rename the file";
      return profile;
    }
    const std::filesystem::path path(setting);
    // Taken before the read: a file replaced meanwhile counts as another one and is read again.
    profile.file = profileFile(setting);
    const std::vector<char> data = readProfile(path, profile.error);
    if (data.empty()) {
      return profile;
    }
    std::array<char, kMaxProfileName> name{};
    profile.transform.reset(fx_color_transform_init_display_icc(data.data(), data.size(), name.data(), name.size()));
    if (profile.transform == nullptr) {
      profile.error = std::format("{} is not a color profile for a display", path.string());
      return profile;
    }
    profile.name = readableName(name.data());
    if (profile.name.empty()) {
      profile.name = path.stem().string();
    }
    return profile;
  }

} // namespace andromeda
