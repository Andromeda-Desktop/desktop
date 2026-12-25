#include "output/color_profile.h"

#include <andromedafx/render/color_profile.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <vector>

namespace andromeda {

  namespace {
    // Measured display profiles are tens of kilobytes; the largest table profiles a few megabytes.
    constexpr std::uintmax_t kMaxProfileSize = 16U * 1024U * 1024U;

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
    const std::filesystem::path path(setting);
    const std::vector<char> data = readProfile(path, profile.error);
    if (data.empty()) {
      return profile;
    }
    std::array<char, 256> name{};
    profile.transform.reset(fx_color_transform_init_display_icc(data.data(), data.size(), name.data(), name.size()));
    if (profile.transform == nullptr) {
      profile.error = std::format("{} is not a color profile for a display", path.string());
      return profile;
    }
    profile.name = name.data();
    if (profile.name.empty()) {
      profile.name = path.stem().string();
    }
    return profile;
  }

} // namespace andromeda
