#include "auth/sign_in_settings.h"

#include "config/config_types.h"
#include "config/enum_option.h"
#include "config/feature_settings.h"

using namespace andromeda::config::schema;

namespace {

  constexpr EnumOption<PasswordMaskStyle> kPasswordMaskStyles[] = {
      {PasswordMaskStyle::CircleFilled, "default", "settings.options.shell.password-style.filled-circles"},
      {PasswordMaskStyle::RandomIcons, "random", "settings.options.shell.password-style.random-icons"},
  };

} // namespace

const SignInSettings& signInSettings(const Config& config) { return config.shell.features.get<SignInSettings>(); }

const andromeda::config::FeatureSettings& signInFeatureSettings() {
  static const Schema<SignInSettings> schema = {
      field(&SignInSettings::polkitAgent, "polkit_agent"),
      enumField(
          &SignInSettings::passwordMaskStyle, "password_style", kPasswordMaskStyles,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "security",
              .group = "authentication",
              .label = "shell.password-style",
              .tags = "polkit lock mask",
              .segmented = true,
          }
      ),
      pathStringField(&SignInSettings::avatarPath, "avatar_path"),
  };
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareKeys<SignInSettings>("shell", "sign-in", schema);
  return feature;
}
