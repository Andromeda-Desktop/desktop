#pragma once

#include "shell/desktop/clock_sizes.h"
#include "shell/desktop/widget_layout.h"

#include <string>
#include <vector>

class ConfigService;
class RenderContext;
class WaylandConnection;

// Where the widgets of the lock screen lie, by the rules of the desktop's: for the lock itself and for its editor. The
// login box is no part of it (lockscreen_login_box).
class LockWidgetLayout {
public:
  void initialize(RenderContext* context, const ConfigService* config, const WaylandConnection& wayland);

  // Every enabled widget of `config` whose screen is there, in saved order: a later one lies over an earlier one.
  [[nodiscard]] std::vector<desktop_widgets::PlacedWidget> place(const LockscreenWidgetsConfig& config);
  // `widget` stretched on the screen `key` to fill `box`, whose top left it keeps: a card in the shape of one of its
  // designs, a clock or a text with the size that fits. As it is while the screen is not there.
  [[nodiscard]] desktop_widgets::PlacedWidget
  stretched(GridWidgetState widget, const std::string& key, const desktop_widgets::WidgetBox& box);

private:
  void readScreens();

  const ConfigService* m_config = nullptr;
  const WaylandConnection* m_wayland = nullptr;
  ClockSizes m_sizes;
  desktop_widgets::WidgetLayout m_layout;
};
