#include "shelf/shelf_settings.h"

#include "config/config_types.h"
#include "shelf/shelf_settings_schema.h"

using namespace andromeda::config::schema;

namespace {

  constexpr EnumOption<ShelfDesign> kDesigns[] = {
      {ShelfDesign::Glass, "glass", "settings.options.shell.shelf-design.glass"},
      {ShelfDesign::Classic, "classic", "settings.options.shell.shelf-design.classic"},
  };

} // namespace

const ShelfSettings& shelfSettings(const Config& config) { return config.shell.features.get<ShelfSettings>(); }

const Schema<ShelfSettings>& shelfSettingsSchema() {
  static const Schema<ShelfSettings> s = {
      enumField(
          &ShelfSettings::design, "design", kDesigns,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "dock",
              .group = "shelf",
              .label = "shell.shelf-design",
              .tags = "shelf files look style design glass boards books covers classic old list tabs",
              .segmented = true,
          }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& shelfFeatureSettings() {
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareSettings<ShelfSettings>("shell", "shelf", shelfSettingsSchema());
  return feature;
}
