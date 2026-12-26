#pragma once

#include "shell/bar/widget_definition.h"
#include "shell/bar/widgets/live_pill_widget.h"

[[nodiscard]] const noctalia::bar::WidgetDefinition<LivePillWidget::Options>& liveLeftWidgetDefinition();
[[nodiscard]] const noctalia::bar::WidgetDefinition<LivePillWidget::Options>& liveAheadWidgetDefinition();
