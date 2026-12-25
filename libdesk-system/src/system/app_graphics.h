#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Which graphics card an app starts on, for a computer with a power-saving card and a fast one. On every other computer
// fastCard() is empty: menus show no choice and launches are left alone.
namespace app_graphics {

  struct Card {
    std::string slot; // PCI address, "0000:01:00.0"
    std::uint32_t vendor = 0;
    std::string driver; // the kernel driver, "nvidia" or "amdgpu"
    bool standard = false; // the card the computer started on, which draws the desktop
    bool discrete = false; // a card of its own rather than a part of the processor
  };

  // Every PCI card that can render, in slot order. Reads only what the kernel keeps in memory, so a card that is powered
  // off stays off. `sysfs` replaces /sys, as $ANDROMEDA_TEST_SYSFS does for a whole process.
  [[nodiscard]] std::vector<Card> cards(const std::filesystem::path& sysfs = {});

  // The card worth offering: a discrete one, when the desktop is drawn by one that is not.
  [[nodiscard]] std::optional<Card> fastCard(const std::vector<Card>& cards);
  [[nodiscard]] std::optional<Card> fastCard();

  // NAME=value settings that make OpenGL and Vulkan in a new process pick `card`.
  [[nodiscard]] std::vector<std::string> environment(const Card& card);

  // What the user saved for an app; Automatic follows PrefersNonDefaultGPU in its desktop entry. `appId` is the desktop
  // id, with or without .desktop.
  enum class Choice : std::uint8_t { Automatic, Fast, Standard };
  [[nodiscard]] Choice savedChoice(std::string_view appId);
  // Written to $XDG_CONFIG_HOME/andromeda/app-graphics.conf, which every Andromeda app that opens files reads too.
  bool saveChoice(std::string_view appId, Choice choice);

  // Whether the app starts on the fast card by itself, where there is one.
  [[nodiscard]] bool startsOnFast(std::string_view appId, bool entryPrefersFast);
  // Turns "always on the fast card" on or off, saving nothing where that is what the desktop entry asks for anyway.
  bool setStartsOnFast(std::string_view appId, bool entryPrefersFast, bool fast);

} // namespace app_graphics
