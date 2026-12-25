#include "shell/bar/widgets/live_pill_widget_definition.h"

using noctalia::bar::field;
using Options = LivePillWidget::Options;

const noctalia::bar::WidgetDefinition<Options>& liveLeftWidgetDefinition() {
  static const noctalia::bar::WidgetDefinition<Options> definition{
      .type = "live_left",
      .fields = {
          field<&Options::files>({.key = "show_files"}),
          field<&Options::downloads>({.key = "show_downloads"}),
          field<&Options::song>({.key = "show_song"}),
          field<&Options::codes>({.key = "show_codes"}),
          field<&Options::weather>({.key = "show_weather"}),
      },
  };
  return definition;
}

const noctalia::bar::WidgetDefinition<Options>& liveAheadWidgetDefinition() {
  static const noctalia::bar::WidgetDefinition<Options> definition{
      .type = "live_ahead",
      .fields = {
          field<&Options::events>({.key = "show_events"}),
          field<&Options::codes>({.key = "show_codes"}),
          field<&Options::downloads>({.key = "show_downloads"}),
          field<&Options::song>({.key = "show_song"}),
          field<&Options::files>({.key = "show_files"}),
          field<&Options::weather>({.key = "show_weather"}),
      },
  };
  return definition;
}
