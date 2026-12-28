#pragma once

#include "config/config_types.h"
#include "render/core/wallpaper_types.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

// Stored values as the choices of a select, and back.
namespace settings {

  // The offered values (ascending), plus `stored` in its place when it is not one of them.
  [[nodiscard]] std::vector<double> choiceValues(std::span<const double> offered, double stored);

  inline constexpr std::string_view kTransitionRandom = "random";
  inline constexpr std::string_view kTransitionNone = "none";
  inline constexpr std::string_view kTransitionSeveral = "several";

  // Random (every effect), none, one effect's key, or several.
  [[nodiscard]] std::string transitionChoice(const std::vector<WallpaperTransition>& stored);
  // The effect keys a choice writes; several keeps the stored ones.
  [[nodiscard]] std::vector<std::string>
  transitionKeys(std::string_view choice, const std::vector<WallpaperTransition>& stored);

} // namespace settings
