#pragma once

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

  // Every page's name beside the page box, on the window's own material like the other apps' sidebars.
  [[nodiscard]] std::unique_ptr<Node> buildSettingsSidebar(SettingsSidebarContext ctx);

} // namespace settings
