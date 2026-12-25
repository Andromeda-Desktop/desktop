#pragma once

#include "shell/bar/widget_definition.h"
#include "shell/bar/widgets/on_screen_keyboard_widget.h"

[[nodiscard]] const noctalia::bar::WidgetDefinition<OnScreenKeyboardWidget::Options>&
onScreenKeyboardWidgetDefinition();
