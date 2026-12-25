#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class Node;
class RovingListNavHost;
class ScrollView;
struct ScrollViewState;

namespace settings {

  struct SettingsPage;

  struct SettingsSidebarContext {
    float scale = 1.0F;
    // In the first screen's order; a gap stands between two groups.
    const std::vector<const SettingsPage*>& pages;
    std::string selected;
    // A number at the end of a page's row ("3" updates); empty for none.
    std::function<std::string(const SettingsPage&)> badge;
    ScrollViewState& scrollState;
    std::function<void(std::string page)> open;
    std::function<void(const Node*)> scrollIntoView;
    ScrollView** outScroll = nullptr;
    // The selected page's row, for the first scroll.
    const Node** outSelected = nullptr;
  };

  // The height of a page's row and of the gap between two groups, unscaled.
  struct SidebarRows {
    float row = 0.0F;
    float gap = 0.0F;
  };
  // So that `names` in `groups` groups all show in a sidebar `height` high: a short window closes them up, as far as a
  // row can still be hit.
  [[nodiscard]] SidebarRows sidebarRows(std::size_t names, std::size_t groups, float height);

  // Every page's name beside the page box, on the window's own material like the other apps' sidebars.
  [[nodiscard]] std::unique_ptr<Node> buildSettingsSidebar(SettingsSidebarContext ctx);
  // Gives the rows of a built sidebar the height that `height` (surface px) has room for; before its layout.
  void fitSettingsSidebar(ScrollView& sidebar, float height, float scale);

} // namespace settings
