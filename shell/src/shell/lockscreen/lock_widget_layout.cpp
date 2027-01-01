#include "shell/lockscreen/lock_widget_layout.h"

#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "design_tokens.h"
#include "widgets/desktop_widget_layout.h"
#include "widgets/lockscreen_login_box.h"

#include <algorithm>
#include <optional>
#include <string_view>
#include <utility>

void LockWidgetLayout::initialize(
    RenderContext* context, const ConfigService* config, const WaylandConnection& wayland
) {
  m_config = config;
  m_wayland = &wayland;
  m_sizes.initialize(context, config, &wayland);
  m_sizes.sizeIn(m_layout);
}

void LockWidgetLayout::readScreens() {
  m_sizes.clear();
  const float scale = desktop_widgets::widgetContentScale(
      m_config != nullptr ? accessibilitySettings(m_config->config()).uiScale : 1.0F
  );
  std::vector<desktop_widgets::LayoutScreen> screens;
  for (const WaylandOutput& output : m_wayland->outputs()) {
    if (!output.done || output.output == nullptr || !output.hasUsableGeometry()) {
      continue;
    }
    const float width = desktop_widgets::outputLogicalWidth(output);
    const float height = desktop_widgets::outputLogicalHeight(output);
    // No bar and no dock stands on a lock screen.
    screens.push_back({
        .key = desktop_widgets::outputKey(output),
        .width = width,
        .height = height,
        .grid = desktop_widgets::gridFor(width, height, Tokens::spaceP24 * scale, scale),
    });
  }
  m_layout.setScreens(std::move(screens), [this](std::string_view name) -> std::optional<std::string> {
    const WaylandOutput* output = desktop_widgets::selectOutput(m_wayland->outputs(), std::string(name)).output;
    return output != nullptr ? std::optional{desktop_widgets::outputKey(*output)} : std::nullopt;
  });
}

std::vector<desktop_widgets::PlacedWidget> LockWidgetLayout::place(const LockscreenWidgetsConfig& config) {
  std::vector<GridWidgetState> widgets = config.widgets;
  std::erase_if(widgets, [](const GridWidgetState& widget) {
    return !widget.enabled || lockscreen_login_box::isLoginBoxWidget(widget);
  });
  // First: loading converts an older form for the screens it finds.
  readScreens();
  m_layout.load(std::move(widgets), config.schemaVersion);
  return m_layout.shown();
}

desktop_widgets::PlacedWidget LockWidgetLayout::stretched(
    GridWidgetState widget, const std::string& key, const desktop_widgets::WidgetBox& box
) {
  widget.outputName = key;
  m_layout.load({widget}, kDesktopWidgetsSchemaVersion);
  const std::string id = m_layout.widgets().front().id;
  return m_layout.resizedTo(id, box).value_or(desktop_widgets::PlacedWidget{std::move(widget), key, box});
}
