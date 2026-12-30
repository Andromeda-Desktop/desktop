#include "wallpaper/wallpaper_settings.h"

#include "config/config_types.h"
#include "config/schema/ranges.h"
#include "util/string_utils.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_settings_schema.h"

#include <memory>

using namespace andromeda::config::schema;

const WallpaperConfig& wallpaperSettings(const Config& config) { return config.features.get<WallpaperConfig>(); }

namespace {
  const Schema<WallpaperAutomationConfig>& wallpaperAutomationSchema() {
    static const Schema<WallpaperAutomationConfig> s = {
        field(
            &WallpaperAutomationConfig::enabled, "enabled",
            RowSpec{
                .section = "wallpaper",
                .group = "automation",
                .label = "wallpaper.automation",
                .tags = "rotate slideshow",
            }
        ),
        field(&WallpaperAutomationConfig::intervalSeconds, "interval_seconds", kWallpaperAutomationIntervalRange),
        // order accepts case-insensitive random|alphabetical|time-of-day.
        custom<WallpaperAutomationConfig>(
            "order",
            [](const toml::table& tbl, WallpaperAutomationConfig& out, std::string_view parentPath, Diagnostics& diag) {
              if (auto v = tbl["order"].value<std::string>()) {
                const std::string lowered = StringUtils::toLower(StringUtils::trim(*v));
                if (auto parsed = enumFromKey(kWallpaperAutomationOrders, lowered)) {
                  out.order = *parsed;
                } else {
                  diag.warn(
                      joinPath(parentPath, "order"), "expected random|alphabetical|time-of-day, got \"" + *v + "\""
                  );
                }
              } else {
                warnWrongType(
                    tbl, "order", parentPath, diag,
                    enumKeyList(kWallpaperAutomationOrders, std::size(kWallpaperAutomationOrders))
                );
              }
            },
            [](toml::table& tbl, const WallpaperAutomationConfig& in) {
              tbl.insert_or_assign("order", std::string(enumToKey(kWallpaperAutomationOrders, in.order)));
            },
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "wallpaper",
                .group = "automation",
                .label = "wallpaper.automation-order",
                .tags = "rotate slideshow",
                .segmented = true,
                .choices = enumChoices(kWallpaperAutomationOrders),
            }
        ),
        pathStringField(&WallpaperAutomationConfig::morning, "morning"),
        pathStringField(&WallpaperAutomationConfig::day, "day"),
        pathStringField(&WallpaperAutomationConfig::evening, "evening"),
        pathStringField(&WallpaperAutomationConfig::night, "night"),
    };
    return s;
  }

  const Schema<WallpaperLiveConfig>& wallpaperLiveSchema() {
    static const Schema<WallpaperLiveConfig> s = {
        enumField(
            &WallpaperLiveConfig::play, "play", kWallpaperLivePlays,
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "wallpaper",
                .group = "live",
                .label = "wallpaper.live-play",
                .tags = "animated moving svg video battery motion",
                .segmented = true,
            }
        ),
        field(
            &WallpaperLiveConfig::pauseInPowerSaver, "pause_in_power_saver",
            RowSpec{
                .section = "wallpaper",
                .group = "live",
                .label = "wallpaper.live-power-saver",
                .tags = "animated moving battery saver",
            }
        ),
        enumField(
            &WallpaperLiveConfig::motion, "motion", kWallpaperLiveMotions,
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "wallpaper",
                .group = "live",
                .label = "wallpaper.live-motion",
                .tags = "animated slow low speed",
                .segmented = true,
            }
        ),
        enumField(
            &WallpaperLiveConfig::smoothness, "smoothness", kWallpaperLiveSmoothness,
            RowSpec{
                .kind = RowSpec::Kind::Select,
                .section = "wallpaper",
                .group = "live",
                .label = "wallpaper.live-smoothness",
                .tags = "animated fps frame rate battery",
                .segmented = true,
            }
        ),
    };
    return s;
  }

  const Schema<WallpaperMonitorOverride>& wallpaperMonitorSchema() {
    static const Schema<WallpaperMonitorOverride> s = {
        field(&WallpaperMonitorOverride::match, "match"),
        optionalBoolField(&WallpaperMonitorOverride::enabled, "enabled"),
        colorSpecField(&WallpaperMonitorOverride::fillColor, "fill_color", /*alwaysEmit=*/false),
        optionalPathStringField(&WallpaperMonitorOverride::directory, "directory"),
        optionalPathStringField(&WallpaperMonitorOverride::directoryLight, "directory_light"),
        optionalPathStringField(&WallpaperMonitorOverride::directoryDark, "directory_dark"),
    };
    return s;
  }
} // namespace

const Schema<WallpaperAutomationConfig>& wallpaperAutomationRowsSchema() { return wallpaperAutomationSchema(); }

const Schema<WallpaperLiveConfig>& wallpaperLiveRowsSchema() { return wallpaperLiveSchema(); }

const Schema<WallpaperConfig>& wallpaperSettingsSchema() {
  static const Schema<WallpaperConfig> s = {
      field(
          &WallpaperConfig::enabled, "enabled",
          RowSpec{
              .section = "wallpaper",
              .group = "general",
              .label = "wallpaper.enabled",
              .tags = "background image",
          }
      ),
      enumField(
          &WallpaperConfig::fillMode, "fill_mode", kWallpaperFillModes,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "wallpaper",
              .group = "general",
              .tags = "scale aspect",
              .segmented = true,
          }
      ),
      colorSpecField(
          &WallpaperConfig::fillColor, "fill_color", /*alwaysEmit=*/true,
          RowSpec{
              .kind = RowSpec::Kind::Color,
              .section = "wallpaper",
              .group = "general",
              .tags = "background solid color",
              .allowNone = true,
          }
      ),
      enumArrayField(
          &WallpaperConfig::transitions, "transition", kWallpaperTransitions, std::optional<WallpaperTransition>{}
      ),
      field(&WallpaperConfig::transitionOnStartup, "transition_on_startup"),
      pathStringField(&WallpaperConfig::directory, "directory"),
      pathStringField(
          &WallpaperConfig::directoryLight, "directory_light",
          RowSpec{
              .kind = RowSpec::Kind::Text,
              .section = "wallpaper",
              .group = "directories",
              .tags = "folder path light theme",
              .placeholderKey = "settings.schema.wallpaper.directory-light.placeholder",
              .browse = RowSpec::Browse::Folder,
          }
      ),
      pathStringField(
          &WallpaperConfig::directoryDark, "directory_dark",
          RowSpec{
              .kind = RowSpec::Kind::Text,
              .section = "wallpaper",
              .group = "directories",
              .tags = "folder path dark theme",
              .placeholderKey = "settings.schema.wallpaper.directory-dark.placeholder",
              .browse = RowSpec::Browse::Folder,
          }
      ),
      field(
          &WallpaperConfig::perMonitorDirectories, "per_monitor_directories",
          RowSpec{.section = "wallpaper", .group = "directories", .tags = "per display folder"}
      ),
      subTable(&WallpaperConfig::automation, "automation", wallpaperAutomationSchema()),
      subTable(&WallpaperConfig::live, "live", wallpaperLiveSchema()),
      namedMap<WallpaperConfig, WallpaperMonitorOverride>(
          &WallpaperConfig::monitorOverrides, "monitor", wallpaperMonitorSchema(),
          [](WallpaperMonitorOverride& o, std::string_view name) { o.match = std::string(name); },
          [](const WallpaperMonitorOverride& o) { return o.match; }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& wallpaperFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = [] {
    andromeda::config::FeatureSettings declared = andromeda::config::declareSettings<WallpaperConfig>(
        andromeda::config::RootPlace::AfterStore, "wallpaper", wallpaperSettingsSchema()
    );
    // The chosen pictures and the favorites live in the same table: WallpaperChoices owns them.
    declared.rootRow->allowUnknownPaths = {
        "wallpaper.default", "wallpaper.last", "wallpaper.monitors", "wallpaper.favorite"
    };
    declared.makeState = [](ConfigService& store) -> std::unique_ptr<andromeda::config::StoredState> {
      return std::make_unique<WallpaperChoices>(store);
    };
    return declared;
  }();
  return feature;
}
