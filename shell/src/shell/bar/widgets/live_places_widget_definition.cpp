#include "shell/bar/widgets/live_places_widget_definition.h"

const noctalia::bar::WidgetDefinition<LivePlacesWidget::Options>& liveCapsulesWidgetDefinition() {
  using Options = LivePlacesWidget::Options;

  static const noctalia::bar::WidgetDefinition<Options> definition{
      .type = "live_capsules",
      .fields = {noctalia::bar::field<&Options::atRest>({.key = "show_at_rest"})},
  };
  return definition;
}
