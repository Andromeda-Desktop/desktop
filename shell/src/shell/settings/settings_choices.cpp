#include "shell/settings/settings_choices.h"

#include "wallpaper/wallpaper_settings.h"

#include <algorithm>

namespace settings {

  std::vector<double> choiceValues(std::span<const double> offered, double stored) {
    std::vector<double> values(offered.begin(), offered.end());
    if (!std::ranges::contains(values, stored)) {
      values.insert(std::ranges::upper_bound(values, stored), stored);
    }
    return values;
  }

  std::string transitionChoice(const std::vector<WallpaperTransition>& stored) {
    if (stored.empty()) {
      return std::string(kTransitionNone);
    }
    const bool all = std::ranges::all_of(kWallpaperTransitions, [&](const auto& option) {
      return std::ranges::contains(stored, option.value);
    });
    if (all) {
      return std::string(kTransitionRandom);
    }
    if (std::ranges::all_of(stored, [&](WallpaperTransition t) { return t == stored.front(); })) {
      return std::string(enumToKey(kWallpaperTransitions, stored.front()));
    }
    return std::string(kTransitionSeveral);
  }

  std::vector<std::string>
  transitionKeys(std::string_view choice, const std::vector<WallpaperTransition>& stored) {
    if (choice == kTransitionNone) {
      return {};
    }
    std::vector<std::string> keys;
    if (choice == kTransitionRandom || choice == kTransitionSeveral) {
      // The default order, so Random reads as the unchanged default.
      for (const WallpaperTransition t : choice == kTransitionRandom ? WallpaperConfig{}.transitions : stored) {
        keys.emplace_back(enumToKey(kWallpaperTransitions, t));
      }
      return keys;
    }
    keys.emplace_back(choice);
    return keys;
  }

} // namespace settings
