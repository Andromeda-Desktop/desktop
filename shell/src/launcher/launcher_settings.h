#pragma once

#include "config/enum_option.h"
#include "launcher/dmenu_entry.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

struct Config;

// Default skin tone of emoji that have tones (Fitzpatrick 1-2 .. 6); None keeps the yellow default.
enum class EmojiSkinTone : std::uint8_t {
  None = 0,
  Light = 1,
  MediumLight = 2,
  Medium = 3,
  MediumDark = 4,
  Dark = 5,
};

enum class LauncherLayout : std::uint8_t {
  Full = 0,
  Simple = 1,
  Start = 2,
};

// How the Start layout shows all apps.
enum class LauncherStartView : std::uint8_t {
  Category = 0,
  Grid = 1,
  List = 2,
};

inline constexpr EnumOption<LauncherStartView> kLauncherStartViews[] = {
    {LauncherStartView::Category, "category", "settings.options.shell.launcher-start-view.category"},
    {LauncherStartView::Grid, "grid", "settings.options.shell.launcher-start-view.grid"},
    {LauncherStartView::List, "list", "settings.options.shell.launcher-start-view.list"},
};

enum class LauncherDefaultView : std::uint8_t {
  Recent = 0,
  Pinned = 1,
  All = 2,
  Categories = 3,
};

struct LauncherProviderConfig {
  std::string name;
  std::string prefix;
  std::optional<bool> global;

  bool operator==(const LauncherProviderConfig&) const = default;
};

// [shell.launcher]. Where the launcher's panel stands is a setting of the panels: [shell.panel] launcher_position.
struct LauncherSettings {
  static constexpr std::int32_t kDefaultWidth = 780; // the sheet of the Full look

  LauncherLayout layout = LauncherLayout::Full;
  std::int32_t width = kDefaultWidth;
  // Full layout only: what its list of apps shows first.
  LauncherDefaultView defaultView = LauncherDefaultView::All;
  LauncherStartView startView = LauncherStartView::Category;
  // Simple layout only: show the category chip row under the search field.
  bool categories = true;
  bool categoryIconsOnly = false;
  bool showIcons = true;
  bool appGrid = false;
  bool trackUsage = true;
  bool sortByUsage = true;
  // Desktop entry IDs shown in manual order in the Pinned view.
  std::vector<std::string> pinned;
  // The other results shown before the ones used last: "provider:id" in the user's order.
  std::vector<std::string> favorites;
  // Short names for web addresses: name -> URL, with {query} where a typed value goes; an empty URL turns off a
  // built-in one.
  std::unordered_map<std::string, std::string> quicklinks;
  // What the user calls a result: nickname -> "provider:id"; an empty target is none.
  std::unordered_map<std::string, std::string> nicknames;
  EmojiSkinTone emojiSkinTone = EmojiSkinTone::None;

  struct DmenuConfig {
    std::vector<DmenuEntryConfig> entries;

    bool operator==(const DmenuConfig&) const = default;
  } dmenu;

  std::vector<LauncherProviderConfig> providers;

  bool operator==(const LauncherSettings&) const = default;
};

// The launcher's settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const LauncherSettings& launcherSettings(const Config& config);
