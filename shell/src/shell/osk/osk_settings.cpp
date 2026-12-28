#include "shell/osk/osk_settings.h"

#include "config/config_types.h"
#include "shell/osk/osk_settings_schema.h"

#include <string_view>
#include <utility>
#include <vector>

using namespace andromeda::config::schema;

const OnScreenKeyboardConfig& onScreenKeyboardSettings(const Config& config) {
  return config.features.get<OnScreenKeyboardConfig>();
}

const Schema<OnScreenKeyboardConfig>& onScreenKeyboardSettingsSchema() {
  const auto row = [](std::string_view label, std::string_view tags) {
    return RowSpec{.section = "desktop", .group = "on-screen-keyboard", .label = label, .tags = tags};
  };
  const auto select = [&](std::string_view label, std::string_view tags, std::vector<RowSpec::Choice> choices) {
    auto spec = row(label, tags);
    spec.kind = RowSpec::Kind::Select;
    spec.segmented = true;
    spec.choices = std::move(choices);
    return spec;
  };
  static const Schema<OnScreenKeyboardConfig> s = {
      field(
          &OnScreenKeyboardConfig::enabled, "enabled",
          row("on-screen-keyboard.enabled", "on-screen keyboard touch virtual osk tablet lock login")
      ),
      field(
          &OnScreenKeyboardConfig::design, "design",
          select(
              "on-screen-keyboard.design", "on-screen keyboard deck pocket size small full",
              {{"deck", "settings.schema.on-screen-keyboard.design.deck"},
               {"pocket", "settings.schema.on-screen-keyboard.design.pocket"}}
          )
      ),
      field(
          &OnScreenKeyboardConfig::look, "look",
          select(
              "on-screen-keyboard.look", "on-screen keyboard look backlit clear glass light",
              {{"backlit", "settings.schema.on-screen-keyboard.look.backlit"},
               {"clear", "settings.schema.on-screen-keyboard.look.clear"}}
          )
      ),
      enumField(
          &OnScreenKeyboardConfig::open, "open", kOnScreenKeyboardOpens,
          select(
              "on-screen-keyboard.open", "on-screen keyboard open automatically touch tap click mouse text field", {}
          )
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& onScreenKeyboardFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<OnScreenKeyboardConfig>(
      andromeda::config::RootPlace::AfterStore, "on_screen_keyboard", onScreenKeyboardSettingsSchema()
  );
  return feature;
}
