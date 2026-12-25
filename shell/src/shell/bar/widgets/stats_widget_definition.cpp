#include "shell/bar/widgets/stats_widget_definition.h"

const noctalia::bar::WidgetDefinition<StatsWidget::Options>& statsWidgetDefinition() {
  using Options = StatsWidget::Options;

  static const noctalia::bar::WidgetDefinition<Options> definition{
      .type = "stats",
      .fields = {noctalia::bar::field<&Options::show>({.key = "values"}),
                 noctalia::bar::field<&Options::showInGame>({.key = "game_values"})},
  };
  return definition;
}
