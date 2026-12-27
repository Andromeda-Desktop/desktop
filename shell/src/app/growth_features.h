#pragma once

class ConfigService;
class PanelManager;

// The closed features tests/growth.sh measures, counted and typed by ANDROMEDA_GROWTH_COUNT and ANDROMEDA_GROWTH_KIND.
// Only a -Dgrowth_test build has them.
void registerGrowthFeatures(PanelManager& panels, ConfigService& config);
