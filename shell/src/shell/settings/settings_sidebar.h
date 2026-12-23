#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

class Flex;
class Node;
class Renderer;
class RovingListNavHost;
class ScrollView;
struct ScrollViewState;

namespace settings {
  struct SettingsPage;

  struct SettingsSidebarContext {
    // Pages to list, in IA order.
    const std::vector<const SettingsPage*>& pages;
    const std::vector<std::string>& availableBars;
    float scale = 1.0F;
    bool globalSearchActive = false;
    const std::string& selectedPage;
    const std::string& selectedBarName;
    std::string& creatingBarName;
    // The More group (Services, Plugins, ...) stays folded unless the user opened it or a page in it is open.
    bool& moreExpanded;

    // The search field sits above the account card; the window owns it because search drives the content.
    std::unique_ptr<Node> searchField;
    // Icon rail: symbols only, names in tooltips, no group captions.
    bool compact = false;
    // Unscaled, from metrics::pageLayoutFor.
    float width = 0.0F;
    float rowHeight = 0.0F;
    // Stack mode: the list fills the window.
    bool fill = false;
    std::string accountName;
    std::string accountAvatarPath;
    Renderer* renderer = nullptr;

    ScrollViewState& sidebarScrollState;

    std::function<void()> clearTransientState;
    std::function<void()> requestRebuild;
    std::function<void(std::string page, std::string bar)> navigate;
    std::function<void()> openAccount;
    std::function<void(std::string)> createBar;
    std::function<void(const Node*)> scrollSidebarNodeIntoView;
    RovingListNavHost** outNav = nullptr;
    ScrollView** outScroll = nullptr;
    const Node** outSelected = nullptr;
  };

  [[nodiscard]] std::unique_ptr<Flex> buildSettingsSidebar(SettingsSidebarContext ctx);

} // namespace settings
