#include "shell/bar/widgets/notification_widget_definition.h"

const noctalia::bar::WidgetDefinition<NotificationWidget::Options>& notificationWidgetDefinition() {
  using noctalia::bar::field;
  using Options = NotificationWidget::Options;

  static const noctalia::bar::WidgetDefinition<Options> definition{
      .type = "notifications",
      .fields = {
          field<&Options::hideWhenNoUnread>({
              .key = "hide_when_no_unread",
          }),
          field<&Options::showCount>({
              .key = "show_count",
          }),
          field<&Options::cellSize>({
              .key = "cell_size",
              .minValue = 0.0,
              .maxValue = 96.0,
              .step = 4.0,
          }),
      },
  };
  return definition;
}
