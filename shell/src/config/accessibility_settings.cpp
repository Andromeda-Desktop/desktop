#include "config/accessibility_settings.h"

#include "config/accessibility_settings_schema.h"
#include "config/config_types.h"
#include "config/schema/ranges.h"

using namespace andromeda::config::schema;

const AccessibilityConfig& accessibilitySettings(const Config& config) {
  return config.features.get<AccessibilityConfig>();
}

const Schema<AccessibilityConfig>& accessibilitySettingsSchema() {
  static const Schema<AccessibilityConfig> s = {
      field(
          &AccessibilityConfig::textScale, "text_scale", kTextScaleRange,
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "text-scale",
              .group = "accessibility",
              .label = "appearance.text-scale",
              .tags = "size font text larger smaller",
          }
      ),
      field(
          &AccessibilityConfig::uiScale, "ui_scale", kUiScaleRange,
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "text-scale",
              .group = "accessibility",
              .label = "appearance.ui-scale",
              .tags = "size scale interface zoom panels",
          }
      ),
      field(
          &AccessibilityConfig::highContrast, "high_contrast",
          RowSpec{
              .section = "text-scale",
              .group = "accessibility",
              .label = "accessibility.high-contrast",
              .tags = "accessibility high contrast visually impaired",
          }
      ),
      field(
          &AccessibilityConfig::flashScreenOnAlerts, "flash_screen_on_alerts",
          RowSpec{
              .section = "accessibility",
              .group = "accessibility",
              .label = "accessibility.flash-screen-on-alerts",
              .tags = "accessibility hearing deaf visual bell flash notification sound",
          }
      ),
      field(&AccessibilityConfig::liveCaptions, "live_captions"),
      enumField(&AccessibilityConfig::captionsSource, "captions_source", kCaptionsSources),
      enumField(&AccessibilityConfig::captionsSize, "captions_size", kCaptionsSizes),
      field(&AccessibilityConfig::captionsInScreenshots, "captions_in_screenshots"),
      field(&AccessibilityConfig::captionsLanguage, "captions_language"),
      field(&AccessibilityConfig::dictationLanguage, "dictation_language"),
      field(&AccessibilityConfig::readVoice, "read_voice"),
      field(&AccessibilityConfig::readRate, "read_rate", Range<float>{0.5F, 3.0F}),
  };
  return s;
}

const andromeda::config::FeatureSettings& accessibilityFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<AccessibilityConfig>(
      andromeda::config::RootPlace::AfterStore, "accessibility", accessibilitySettingsSchema()
  );
  return feature;
}
