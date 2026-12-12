#pragma once

#include "compositors/mirror_control.h"
#include "compositors/output_management.h"

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <utility>
#include <vector>

class Flex;
class Label;

namespace settings {

  struct SettingsDisplaysContext {
    float scale = 1.0F;
    const OutputManagement* outputs = nullptr;
    // Null when the compositor has no dsk_output_manager_v1.
    const MirrorControl* mirrors = nullptr;
    // Desired state, one entry per head, in head order.
    std::span<const OutputHeadConfig> edits;
    bool dirty = false;
    int confirmSecondsLeft = 0; // > 0 while a just-applied change awaits Keep or Revert
    // Receives the countdown label while confirmSecondsLeft > 0.
    Label** confirmLabelOut = nullptr;
    std::string error;
    // Shown in the action bar while nothing is dirty, e.g. after a revert.
    std::string note;
    // The action bar goes here when set (pinned under the page), else at the end of the content.
    Flex* footer = nullptr;
    bool advancedOpen = false;
    std::function<void(bool)> setAdvancedOpen;
    std::string selected; // head name of the display whose card is shown; empty = the first
    std::function<void(std::string)> select;
    std::function<void(OutputHeadConfig)> edit;
    std::function<void()> apply;
    std::function<void()> discard;
    std::function<void()> keep;
    std::function<void()> revert;
    // An empty source stops mirroring.
    std::function<void(std::string target, std::string source)> setMirror;
    // Display properties the compositor saves itself (MirrorControl::setProperty); applied at once, not by Apply.
    std::function<void(std::string target, std::string key, std::string value)> setProperty;
  };

  void addSettingsDisplays(Flex& content, const SettingsDisplaysContext& ctx);

  enum class DisplayPlacement : std::uint8_t {
    RightOf,
    LeftOf,
    Above,
    Below,
  };

  // Size in layout coordinates: mode size divided by scale, with width and height swapped for 90 and 270 degree
  // transforms.
  [[nodiscard]] std::pair<int, int> displayLogicalSize(const OutputHead& head, const OutputHeadConfig& config);

  // Top-left position that puts a display of `size` against the given edge of `anchor`, aligned to its top or left.
  [[nodiscard]] std::pair<int, int> displayPlacementPosition(
      const OutputHeadConfig& anchor, std::pair<int, int> anchorSize, std::pair<int, int> size,
      DisplayPlacement placement
  );

} // namespace settings
