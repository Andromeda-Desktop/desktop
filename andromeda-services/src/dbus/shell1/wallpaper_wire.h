#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <sdbus-c++/Types.h>
#include <string>
#include <string_view>

// org.andromeda.Wallpaper1 at /org/andromeda/Wallpaper1 on the shell's bus name: the wallpaper choices, for the
// Wallpaper app. Properties: Version (u); Outputs a(ssssss), one Selection per display; All (ssssss), the Selection of
// All Displays with an empty name; Lock (ssssss), the lock screen's Selection, named kLockScreen, whose empty wallpaper
// is the desktop's (since version 2); FillMode (s); Favorites a(ss); LightMode (b); Sort (s); Flatten (b).
// PropertiesChanged is sent while the app runs.
// Methods: Apply(s output, s value, b favoriteTheme), SetFillMode(s), AddFavorite(s output, s path),
// RemoveFavorite(s path), SetView(s sort, b flatten), and since version 2 SetFolder(s output, s path), which writes the
// folder that output's Selection names for the look in use. An empty output is All Displays; Apply and SetFolder take
// kLockScreen too. A value or path is an absolute file path or "color:#rrggbb"; the lock screen also takes the files it
// plays, and "" for the desktop's wallpaper.
namespace wallpaper_wire {
  inline constexpr auto kApp = "dev.andromeda.Wallpaper";
  inline constexpr auto kService = "org.andromeda.Shell1";
  inline constexpr auto kPath = "/org/andromeda/Wallpaper1";
  inline constexpr auto kInterface = "org.andromeda.Wallpaper1";
  inline constexpr std::uint32_t kVersion = 2;

  inline constexpr auto kVersionProperty = "Version";
  inline constexpr auto kOutputs = "Outputs";
  inline constexpr auto kAll = "All";
  inline constexpr auto kLock = "Lock";
  inline constexpr auto kFillMode = "FillMode";
  inline constexpr auto kFavorites = "Favorites";
  inline constexpr auto kLightMode = "LightMode";
  inline constexpr auto kSort = "Sort";
  inline constexpr auto kFlatten = "Flatten";

  inline constexpr auto kApply = "Apply";
  inline constexpr auto kSetFillMode = "SetFillMode";
  inline constexpr auto kAddFavorite = "AddFavorite";
  inline constexpr auto kRemoveFavorite = "RemoveFavorite";
  inline constexpr auto kSetView = "SetView";
  inline constexpr auto kSetFolder = "SetFolder";

  // The Wallpaper app's action that opens it with the lock screen to pick for.
  inline constexpr auto kLockScreenAction = "lock-screen";
  // No connector has this name.
  inline constexpr auto kLockScreen = "lock-screen";

  inline constexpr auto kUnknownOutput = "org.andromeda.Wallpaper1.Error.UnknownOutput";
  inline constexpr auto kBadPath = "org.andromeda.Wallpaper1.Error.BadPath";
  inline constexpr auto kBadColor = "org.andromeda.Wallpaper1.Error.BadColor";
  inline constexpr auto kBadValue = "org.andromeda.Wallpaper1.Error.BadValue";
  inline constexpr auto kTooLong = "org.andromeda.Wallpaper1.Error.TooLong";

  inline constexpr std::size_t kMaxPathBytes = 4096;
  inline constexpr std::size_t kMaxOutputBytes = 256;
  inline constexpr std::string_view kColorPrefix = "color:";

  // Name, label, current wallpaper, folder in light, folder in dark, the colour a colour picker starts at ("" for none).
  using Selection = sdbus::Struct<std::string, std::string, std::string, std::string, std::string, std::string>;
  // Path and the theme it brings: "light", "dark" or "".
  using Favorite = sdbus::Struct<std::string, std::string>;

  inline constexpr std::array<std::string_view, 6> kFillModes{"center", "crop", "fit", "stretch", "repeat", "span"};
  inline constexpr std::array<std::string_view, 5> kSortModes{
      "name_asc", "name_desc", "date_asc", "date_desc", "random"
  };
} // namespace wallpaper_wire
