#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class Flex;
class Label;
class Node;

namespace settings {

  struct SettingsPage;
  enum class PageGroup : std::uint8_t;

  // A page in the list: what it is, and what it is set to now.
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
    float width = 0.0F; // of the list, unscaled
    std::vector<HomeGroup> groups;
    std::function<void(std::string page)> open;
    std::function<void(const Node*)> scrollIntoView;
    // The value label of every place that has a value, by page.
    std::unordered_map<const SettingsPage*, Label*>* outValues = nullptr;
  };

  // Every page as one list, for a window with no sidebar.
  void addSettingsHome(Flex& content, SettingsHomeContext ctx);

} // namespace settings
