#pragma once

#include "system/xkb_layout_catalog.h"
#include "compositors/settings_control.h"

#include <functional>
#include <string>

class Flex;
class Renderer;

namespace settings {

  class SettingsControlFactory;

  struct SettingsInputContext {
    float scale = 1.0F;
    const SettingsControl* input = nullptr;
    const xkb::Catalog* catalog = nullptr;
    std::function<void(std::string key, std::string value)> set;
    SettingsControlFactory* factory = nullptr;
    Renderer* renderer = nullptr;
    std::string wallpaper; // under the pointers of each size
    // The mouse, touchpad and pointer; otherwise the keyboard.
    bool pointer = false;
    // The compositor's name for the layout typed with now; empty when it names none.
    std::string layoutInUse;
    // What was typed into the try box, kept so a rebuild does not take it.
    std::string* tryText = nullptr;
    std::function<void(std::string)> openPage;
  };

  void addSettingsInput(Flex& content, const SettingsInputContext& ctx);

} // namespace settings
