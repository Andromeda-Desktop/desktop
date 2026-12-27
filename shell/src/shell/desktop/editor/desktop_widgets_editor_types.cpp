#include "shell/desktop/editor/desktop_widgets_editor_types.h"

DesktopWidgetsEditorProfile DesktopWidgetsEditorProfile::desktop() {
  return DesktopWidgetsEditorProfile{
      .logSection = "desktop",
      .layerNamespace = "andromeda-desktop-widgets-editor",
      .widgetIdPrefix = "desktop-widget-",
      .titleKey = "desktop-widgets.editor.title",
      .showLockscreenLoginPreview = false,
      .rotatesAndFlips = false,
  };
}

DesktopWidgetsEditorProfile DesktopWidgetsEditorProfile::lockscreen() {
  return DesktopWidgetsEditorProfile{
      .logSection = "lockscreen",
      .layerNamespace = "andromeda-lockscreen-widgets-editor",
      .widgetIdPrefix = "lockscreen-widget-",
      .titleKey = "desktop-widgets.editor.title-lockscreen",
      .showLockscreenLoginPreview = true,
  };
}
