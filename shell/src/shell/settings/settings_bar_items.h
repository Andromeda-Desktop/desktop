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

  struct BarItemsContext {
    const BarWidgetEditorContext* editor = nullptr;
    Renderer* renderer = nullptr;
    std::optional<BarRemoval>* removed = nullptr;
  };

  // What the bar shows, a row for each of its three parts with its items in columns: drag to move, press for the item's
  // own settings, "×" under the pointer to take off, "+" at the end to add. The line under them says so, or brings back
  // what "×" took off. `lanes` is the row of the first lane. Returns the card.
  Flex* addBarItems(Flex& content, const SettingEntry& lanes, const BarItemsContext& ctx);

} // namespace settings
