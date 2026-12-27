#pragma once

#include "config/config_types.h"
#include "dock/dock_settings.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

class Flex;
class Renderer;

namespace settings {

  // The pictures over the groups of the first screen are drawn in units of this size and scaled to the column.
  inline constexpr float kHomePictureWidth = 208.0F;
  inline constexpr float kHomePictureHeight = 160.0F;

  struct HomePictureContext {
    float width = 0.0F; // on screen; the height follows
    Renderer* renderer = nullptr;
    std::string wallpaper; // a picture file, or empty
    // The Desktop picture's parts open their own pages.
    DockEdge dockEdge = DockEdge::Bottom;
    bool dockShown = true;
    std::function<void(std::string page)> open;
    // The account on the picture of This Computer.
    std::string avatar;
    std::string initial;
  };

  // The desktop with its bar, dock and window; the screens; what is connected; the windows; the person.
  [[nodiscard]] std::unique_ptr<Flex> homeDesktopPicture(const HomePictureContext& ctx);
  [[nodiscard]] std::unique_ptr<Flex> homeDevicesPicture(const HomePictureContext& ctx);
  [[nodiscard]] std::unique_ptr<Flex> homeConnectionsPicture(const HomePictureContext& ctx);
  [[nodiscard]] std::unique_ptr<Flex> homeWindowsPicture(const HomePictureContext& ctx);
  [[nodiscard]] std::unique_ptr<Flex> homeComputerPicture(const HomePictureContext& ctx);

} // namespace settings
