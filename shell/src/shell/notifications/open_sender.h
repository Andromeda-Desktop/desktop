#pragma once

#include "notification/notification.h"
#include "shell/panel/panel_manager.h"
#include "system/app_open.h"

#include <cstdint>
#include <string>
#include <string_view>

class CompositorPlatform;

namespace notification_sender {

  enum class Opened : std::uint8_t { Nothing, App, PhonePage };

  // A tap on another app's notification without an action of its own: its app, by desktop entry and then by name. A
  // phone's app that this computer does not have opens the phone's page, which replaces the open panel.
  inline Opened open(CompositorPlatform* platform, const std::string& desktopEntry, const std::string& name) {
    if (app_open::open(platform, desktopEntry) || app_open::open(platform, name)) {
      return Opened::App;
    }
    if (std::string_view(desktopEntry) != kLinkDesktopEntry) {
      return Opened::Nothing;
    }
    PanelManager::instance().openPanel("control-center", PanelOpenRequest{.context = "detail-phone"});
    return Opened::PhonePage;
  }

} // namespace notification_sender
