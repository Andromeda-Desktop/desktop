#pragma once

#include "wlr_color.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace andromeda {

  // `color_profile` of an output that takes the display's own description (its EDID) instead of a file.
  inline constexpr std::string_view kNativeColorProfile = "display";

  struct ColorTransformUnref {
    void operator()(wlr_color_transform* transform) const { wlr_color_transform_unref(transform); }
  };

  // Tells a profile file from another one put in its place under the same name.
  struct ProfileFile {
    std::filesystem::file_time_type written;
    std::uintmax_t size = 0;
    bool operator==(const ProfileFile&) const = default;
  };

  // Of the file a `color_profile` value names; nothing for kNativeColorProfile and a file that is not there.
  [[nodiscard]] std::optional<ProfileFile> profileFile(std::string_view setting);

  // How a display shows color, and the transform that corrects desktop content for it.
  struct ColorProfile {
    std::string setting; // the `color_profile` value this was made from; empty for none
    std::string name;    // the description stored in the profile
    std::string error;   // why there is no transform for `setting`
    std::unique_ptr<wlr_color_transform, ColorTransformUnref> transform;
    std::optional<ProfileFile> file{}; // as it was when read
  };

  // Whether an EDID's primaries describe a display: distinct corners around the white point.
  [[nodiscard]] bool usablePrimaries(const wlr_color_primaries* primaries);

  // `setting` is kNativeColorProfile or the absolute path of an ICC profile; `native` is the display's own
  // description, or nullptr.
  [[nodiscard]] ColorProfile loadColorProfile(std::string_view setting, const wlr_color_primaries* native);

} // namespace andromeda
