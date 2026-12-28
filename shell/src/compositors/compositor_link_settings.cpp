#include "compositors/compositor_link_settings.h"

#include "config/config_types.h"
#include "config/feature_settings.h"

using namespace andromeda::config::schema;

const CompositorLinkSettings& compositorLinkSettings(const Config& config) {
  return config.shell.features.get<CompositorLinkSettings>();
}

const andromeda::config::FeatureSettings& compositorLinkFeatureSettings() {
  static const Schema<CompositorLinkSettings> schema = {
      field(
          &CompositorLinkSettings::audioProvider, "andromeda_audio_provider_enabled",
          RowSpec{
              .section = "services",
              .group = "audio",
              .label = "shell.andromeda-audio-provider",
              .tags = "andromeda audio spectrum shader effects provider",
          }
      ),
      field(
          &CompositorLinkSettings::overviewClosesOnLaunch, "andromeda_overview_close_on_launch_enabled",
          RowSpec{
              .section = "overview",
              .group = "overview",
              .label = "shell.andromeda-overview-close-on-launch",
              .tags = "andromeda overview close app launch launcher",
          }
      ),
  };
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareKeys<CompositorLinkSettings>("shell", "compositor-link", schema);
  return feature;
}
