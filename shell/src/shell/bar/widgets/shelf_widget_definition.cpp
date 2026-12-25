#include "shell/bar/widgets/shelf_widget_definition.h"

const noctalia::bar::WidgetDefinition<ShelfWidget::Options>& shelfWidgetDefinition() {
  using Options = ShelfWidget::Options;

  static const noctalia::bar::WidgetDefinition<Options> definition{
      .type = "shelf",
      .fields = {noctalia::bar::field<&Options::glyph>({
          .key = "glyph",
          .control = settings::WidgetControlKind::Glyph,
      })},
      .glyph = [](const Options& options) { return options.glyph; },
  };
  return definition;
}
