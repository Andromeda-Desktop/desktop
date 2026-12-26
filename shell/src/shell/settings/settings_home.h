#pragma once

#include "shell/settings/settings_home_pictures.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class Flex;
class Label;
class Node;
class RovingListNavHost;

namespace settings {

  struct SettingsPage;
  enum class PageGroup : std::uint8_t;
  namespace metrics {
    enum class HomeLayout : std::uint8_t;
  }

  // A page on the first screen: what it is, and what it is set to now.
  struct HomePlace {
    const SettingsPage* page = nullptr;
    std::string value; // empty: the name stands alone
    // Places with one obvious switch (Wi-Fi, Bluetooth) carry it.
    std::optional<bool> on;
    std::function<void(bool)> setOn;
  };

  struct HomeGroup {
    PageGroup group{};
    std::vector<HomePlace> places;
  };

  struct SettingsHomeContext {
    float scale = 1.0F;
    float width = 0.0F;  // of the page, unscaled
    float height = 0.0F; // of the room below the title bar, unscaled
    metrics::HomeLayout layout{};
    std::vector<HomeGroup> groups;
    HomePictureContext picture;
    std::function<void(std::string page)> open;
    std::function<void(const Node*)> scrollIntoView;
    // One keyboard list per column, left to right.
    std::vector<RovingListNavHost*>* outColumns = nullptr;
    // The value label of every place that has a value, by page.
    std::unordered_map<const SettingsPage*, Label*>* outValues = nullptr;
  };

  // The first screen: every page at once, in five columns under their pictures, or as one list in a narrow window.
  void addSettingsHome(Flex& content, SettingsHomeContext ctx);

} // namespace settings
