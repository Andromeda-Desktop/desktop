#include "shell/bar/widgets/control_center_widget_definition.h"

#include "shell/bar/widgets/glyph_button_definition.h"

const noctalia::bar::WidgetDefinition<ControlCenterWidget::Options>& controlCenterWidgetDefinition() {
  using Options = ControlCenterWidget::Options;

  static const noctalia::bar::WidgetDefinition<Options> definition{
      .type = "control-center",
      .fields = noctalia::bar::glyphButtonFields<Options>(noctalia::bar::field<&Options::cellSize>({
          .key = "cell_size",
          .minValue = 0.0,
          .maxValue = 96.0,
          .step = 4.0,
      })),
      .glyph = [](const Options& options) { return options.glyph; },
  };
  return definition;
}
