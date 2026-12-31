#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

// Where Deck stands on a screen: the way it can go from left to right and from top to bottom, each as a share, so the
// place holds on a screen of another size. It rests at the bottom, in the middle.
struct OskSpot {
  float x = 0.5F;
  float y = 1.0F;

  bool operator==(const OskSpot&) const = default;
};

// The part of a screen the case may lie in, and the case's size, in the screen's coordinates.
struct OskField {
  std::int32_t left = 0;
  std::int32_t top = 0;
  std::int32_t right = 0;
  std::int32_t bottom = 0;
  std::int32_t caseW = 0;
  std::int32_t caseH = 0;

  struct Corner {
    std::int32_t x = 0;
    std::int32_t y = 0;
    bool operator==(const Corner&) const = default;
  };

  [[nodiscard]] std::int32_t wayX() const noexcept { return std::max(0, right - left - caseW); }
  [[nodiscard]] std::int32_t wayY() const noexcept { return std::max(0, bottom - top - caseH); }

  [[nodiscard]] Corner cornerAt(const OskSpot& spot) const noexcept {
    return {
        left + static_cast<std::int32_t>(std::lround(spot.x * static_cast<float>(wayX()))),
        top + static_cast<std::int32_t>(std::lround(spot.y * static_cast<float>(wayY()))),
    };
  }

  // A side with no way to go keeps the share of `before`, for the next screen.
  [[nodiscard]] OskSpot spotAt(Corner corner, const OskSpot& before = {}) const noexcept {
    const auto share = [](std::int32_t at, std::int32_t way, float kept) {
      return way > 0 ? std::clamp(static_cast<float>(at) / static_cast<float>(way), 0.0F, 1.0F) : kept;
    };
    return {share(corner.x - left, wayX(), before.x), share(corner.y - top, wayY(), before.y)};
  }

  // A corner dragged close to an edge, or to the middle between left and right, goes there.
  [[nodiscard]] Corner pulled(Corner corner, std::int32_t reach) const noexcept {
    corner.x = std::clamp(corner.x, left, left + wayX());
    corner.y = std::clamp(corner.y, top, top + wayY());
    for (const std::int32_t x : {left, left + wayX(), left + wayX() / 2}) {
      if (std::abs(corner.x - x) <= reach) {
        corner.x = x;
        break;
      }
    }
    for (const std::int32_t y : {top, top + wayY()}) {
      if (std::abs(corner.y - y) <= reach) {
        corner.y = y;
        break;
      }
    }
    return corner;
  }
};

[[nodiscard]] inline std::string oskSpotText(const OskSpot& spot) {
  return std::format("{:.4f} {:.4f}", spot.x, spot.y);
}

// Anything but two shares is no spot.
[[nodiscard]] inline std::optional<OskSpot> oskSpotFrom(std::string_view text) noexcept {
  const auto space = text.find(' ');
  if (space == std::string_view::npos) {
    return std::nullopt;
  }
  const auto share = [](std::string_view part) -> std::optional<float> {
    float value = 0.0F;
    const auto [end, error] = std::from_chars(part.data(), part.data() + part.size(), value);
    if (error != std::errc{} || end != part.data() + part.size() || !(value >= 0.0F && value <= 1.0F)) {
      return std::nullopt;
    }
    return value;
  };
  const auto x = share(text.substr(0, space));
  const auto y = share(text.substr(space + 1));
  return x.has_value() && y.has_value() ? std::optional(OskSpot{*x, *y}) : std::nullopt;
}
