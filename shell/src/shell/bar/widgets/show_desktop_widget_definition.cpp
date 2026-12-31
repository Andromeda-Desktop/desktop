#include "shell/bar/widgets/show_desktop_widget_definition.h"

const noctalia::bar::WidgetDefinition<ShowDesktopWidget::Options>& showDesktopWidgetDefinition() {
  using noctalia::bar::field;
  using Options = ShowDesktopWidget::Options;

  static const noctalia::bar::WidgetDefinition<Options> definition{
      .type = "show_desktop",
      .fields = {field<&Options::moves>({.key = "moves"})},
  };
  return definition;
}
