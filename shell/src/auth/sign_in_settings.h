#pragma once

#include <cstdint>
#include <string>

struct Config;
namespace andromeda::config {
  struct FeatureSettings;
}

enum class PasswordMaskStyle : std::uint8_t {
  CircleFilled = 0,
  RandomIcons = 1,
};

// The password prompts and the picture beside them: `polkit_agent`, `password_style` and `avatar_path` of [shell].
struct SignInSettings {
  bool polkitAgent = true;
  PasswordMaskStyle passwordMaskStyle = PasswordMaskStyle::CircleFilled;
  std::string avatarPath;

  bool operator==(const SignInSettings&) const = default;
};

// The settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const SignInSettings& signInSettings(const Config& config);
[[nodiscard]] const andromeda::config::FeatureSettings& signInFeatureSettings();
