#include "config/theme_settings.h"

#include "config/config_types.h"
#include "config/theme_settings_schema.h"

using namespace andromeda::config::schema;

const ThemeConfig& themeSettings(const Config& config) { return config.features.get<ThemeConfig>(); }

const Schema<ThemeConfig>& themeSettingsSchema() {
  static const Schema<ThemeConfig> s = {
      // Retired keys (one token palette, no app templates): read and dropped so old configs load without a warning.
      retiredField<ThemeConfig>("source"),
      retiredField<ThemeConfig>("builtin"),
      retiredField<ThemeConfig>("community_palette"),
      retiredField<ThemeConfig>("custom_palette"),
      retiredField<ThemeConfig>("wallpaper_scheme"),
      retiredField<ThemeConfig>("templates"),
      enumField(
          &ThemeConfig::mode, "mode", kThemeModes,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "appearance",
              .group = "theme",
              .label = "appearance.theme-mode",
              .tags = "dark light auto colors",
              .segmented = true,
          }
      ),
      enumField(
          &ThemeConfig::shellMode, "shell_mode", kShellThemeModes,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "appearance",
              .group = "theme",
              .label = "appearance.shell-theme-mode",
              .tags = "dark light auto follow shell apps templates colors",
              .segmented = true,
          }
      ),
      field(
          &ThemeConfig::pureBlackDark, "pure_black_dark",
          RowSpec{.section = "appearance", .group = "theme", .tags = "oled amoled true black background contrast"}
      ),
      field(
          &ThemeConfig::toolkitThemes, "toolkit_themes",
          RowSpec{
              .section = "appearance",
              .group = "theme",
              .tags = "gtk qt kde fcitx5 libadwaita apps colors accent theme",
          }
      ),
      enumField(&ThemeConfig::accentSource, "accent_source", kAccentSources),
      field(&ThemeConfig::desktopTheme, "desktop_theme"),
  };
  return s;
}

const andromeda::config::FeatureSettings& themeFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<ThemeConfig>(
      andromeda::config::RootPlace::AfterStore, "theme", themeSettingsSchema()
  );
  return feature;
}
