#include "bar/panel_anchor_settings.h"

#include "config/config_types.h"
#include "config/feature_settings.h"

using namespace andromeda::config::schema;

const std::string& panelAnchorBar(const Config& config) {
  return config.shell.features.get<PanelAnchorSettings>().bar;
}

const andromeda::config::FeatureSettings& panelAnchorFeatureSettings() {
  static const Schema<PanelAnchorSettings> schema = {
      stringIfNonEmptyField(&PanelAnchorSettings::bar, "panel_anchor_bar"),
  };
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareKeys<PanelAnchorSettings>("shell", "panel-anchor", schema);
  return feature;
}
