#include "config/locale_settings.h"

#include "config/config_types.h"
#include "config/feature_settings.h"

using namespace andromeda::config::schema;

const LocaleSettings& localeSettings(const Config& config) { return config.shell.features.get<LocaleSettings>(); }

const andromeda::config::FeatureSettings& localeFeatureSettings() {
  static const Schema<LocaleSettings> schema = {
      stringIfNonEmptyField(
          &LocaleSettings::lang, "lang",
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "text-scale",
              .group = "text",
              .label = "appearance.language",
              .tags = "locale translation",
              .options = RowSpec::Options::Languages,
          }
      ),
      field(
          &LocaleSettings::timeFormat, "time_format",
          RowSpec{
              .kind = RowSpec::Kind::Text,
              .section = "shell",
              .group = "general",
              .tags = "clock time format strftime chrono",
              .placeholder = "{:%H:%M}",
          }
      ),
      field(
          &LocaleSettings::dateFormat, "date_format",
          RowSpec{
              .kind = RowSpec::Kind::Text,
              .section = "shell",
              .group = "general",
              .tags = "calendar date format strftime chrono",
              .placeholder = "%A, %x",
          }
      ),
  };
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareKeys<LocaleSettings>("shell", "locale", schema);
  return feature;
}
