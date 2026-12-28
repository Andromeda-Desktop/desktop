#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

class Flex;
class Renderer;

namespace settings {

  struct BarWidgetEditorContext;
  struct SettingEntry;

  // What "×" last took off the bar, while its lane stands as that left it.
  struct BarRemoval {
    std::vector<std::string> path;
    std::vector<std::string> before;
    std::vector<std::string> after;
    std::string name;
  };

  struct BarPictureContext {
    const BarWidgetEditorContext* editor = nullptr;
    Renderer* renderer = nullptr;
    std::string wallpaper;
    std::optional<BarRemoval>* removed = nullptr;
    std::function<void()> rebuild;
  };

  // The bar drawn large over the wallpaper, a chip for each item in its three parts: drag to move, "×" to take off,
  // press for the item's own settings, "+" to add. `lanes` is the row of the first lane. Returns the drawing.
  Flex* addBarPicture(Flex& content, const SettingEntry& lanes, const BarPictureContext& ctx);

} // namespace settings
