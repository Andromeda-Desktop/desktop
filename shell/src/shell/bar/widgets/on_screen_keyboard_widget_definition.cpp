#include "shell/bar/widgets/on_screen_keyboard_widget_definition.h"

#include "shell/bar/widgets/glyph_button_definition.h"

const noctalia::bar::WidgetDefinition<OnScreenKeyboardWidget::Options>& onScreenKeyboardWidgetDefinition() {
  using noctalia::bar::field;
  using Options = OnScreenKeyboardWidget::Options;

  static const noctalia::bar::WidgetDefinition<Options> definition{
      .type = "on_screen_keyboard",
      .fields = noctalia::bar::glyphButtonFields<Options>(field<&Options::show>({
          .key = "show",
          .choices =
              {
                  {
                      .value = OnScreenKeyboardWidget::Show::Touch,
                      .configValue = "touch",
                      .labelKey = "settings.widgets.options.touch-screen",
                  },
                  {
                      .value = OnScreenKeyboardWidget::Show::Always,
                      .configValue = "always",
                      .labelKey = "settings.widgets.options.always",
                  },
              },
      })),
      .glyph = [](const Options& options) { return options.glyph; },
  };
  return definition;
}
