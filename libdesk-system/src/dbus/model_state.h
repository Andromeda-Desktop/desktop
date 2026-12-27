#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

// A model that a service downloads: the speech voices and languages, and the scripts of the picture text reader.
enum class ModelState : std::uint8_t {
  Included, // part of the package
  Absent,
  Loading,
  Ready,
  Broken,
};
// Why the last download ended without the model.
enum class ModelFailure : std::uint8_t { Offline, NoSpace, Checksum, Failed };

// A state this build does not know offers the download, as an absent model does.
[[nodiscard]] constexpr ModelState modelStateFromWire(std::string_view state) noexcept {
  return state == "included" ? ModelState::Included
      : state == "loading"   ? ModelState::Loading
      : state == "ready"     ? ModelState::Ready
      : state == "broken"    ? ModelState::Broken
                             : ModelState::Absent;
}

// The `reason` of ModelChanged; none for an empty one.
[[nodiscard]] constexpr std::optional<ModelFailure> modelFailureFromWire(std::string_view reason) noexcept {
  if (reason.empty()) {
    return std::nullopt;
  }
  return reason == "offline" ? ModelFailure::Offline
      : reason == "no-space" ? ModelFailure::NoSpace
      : reason == "checksum" ? ModelFailure::Checksum
                             : ModelFailure::Failed;
}
