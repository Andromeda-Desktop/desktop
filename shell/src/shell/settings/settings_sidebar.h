#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class Node;
class Renderer;
class ScrollView;
struct ScrollViewState;

namespace settings {

  struct SettingsPage;

  // The page that the user's picture and name stand for, at the top of the sidebar instead of among the names.
  inline constexpr std::string_view kSidebarProfilePage = "users-password";

  struct SettingsSidebarContext {
    float scale = 1.0F;
    // In the first screen's order; a gap stands between two groups.
    const std::vector<const SettingsPage*>& pages;
    std::string selected;
    // A number at the end of a page's row ("3" updates); empty for none.
    std::function<std::string(const SettingsPage&)> badge;
    std::unique_ptr<Node> search;
    Renderer* renderer = nullptr;
    std::string userName;
    std::string userCaption;
    // Empty or unreadable: the first letter of the name.
    std::string avatar;
    ScrollViewState& scrollState;
    std::function<void(std::string page)> open;
    std::function<void(const Node*)> scrollIntoView;
    ScrollView** outScroll = nullptr;
    // The selected page's row in the list, for the first scroll.
    const Node** outSelected = nullptr;
  };

  // The height of a page's row and of the gap between two groups, unscaled.
  struct SidebarRows {
    float row = 0.0F;
    float gap = 0.0F;
  };
  // So that `names` in `groups` groups all show in a list `height` high: a short window closes them up, as far as a
  // row can still be hit.
  [[nodiscard]] SidebarRows sidebarRows(std::size_t names, std::size_t groups, float height);

  // The search field, the user and every page's name, on the window's own material.
  [[nodiscard]] std::unique_ptr<Node> buildSettingsSidebar(SettingsSidebarContext ctx);
  // Gives the rows of a built list the height that `height` (surface px) has room for; before its layout.
  void fitSettingsSidebar(ScrollView& list, float height, float scale);

} // namespace settings
