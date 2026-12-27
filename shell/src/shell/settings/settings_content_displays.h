#pragma once

#include "compositors/mirror_control.h"
#include "compositors/output_management.h"
#include "shell/settings/settings_color_profiles.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class BrightnessService;
class Flex;
class Label;
class Renderer;
class Slider;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  // What the page holds open; the window clears it on leaving.
  struct DisplaysPageState {
    bool moreScreen = false;
    bool moreNight = false;
  };

  struct SettingsDisplaysContext {
    float scale = 1.0F;
    const OutputManagement* outputs = nullptr;
    // Null when the compositor has no dsk_output_manager_v1.
    const MirrorControl* mirrors = nullptr;
    // Desired state, one entry per head, in head order.
    std::span<const OutputHeadConfig> edits;
    int confirmSecondsLeft = 0; // > 0 while a just-applied change awaits Keep or Revert
    // Receives the countdown label while confirmSecondsLeft > 0.
    Label** confirmLabelOut = nullptr;
    std::string error;
    // Shown in the action bar while nothing is dirty, e.g. after a revert.
    std::string note;
    // The action bar goes here when set (pinned under the page), else at the end of the content.
    Flex* footer = nullptr;
    std::string selected; // head name of the display whose card is shown; empty = the first
    std::function<void(std::string)> select;
    std::function<void(OutputHeadConfig)> edit;
    std::function<void()> keep;
    std::function<void()> revert;
    // An empty source stops mirroring.
    std::function<void(std::string target, std::string source)> setMirror;
    // Display properties the compositor saves itself (MirrorControl::setProperty); applied at once, not by Apply.
    std::function<void(std::string target, std::string key, std::string value)> setProperty;
    // Blocks logind handle-lid-switch so apps stay awake when the lid is closed.
    bool lidKeepAwake = false;
    bool lidKeepAwakeAvailable = false;
    std::function<void(bool)> setLidKeepAwake;
    // logind already ignores the lid on battery and on AC (an empty AC action follows battery).
    bool lidIgnoredByPolicy = false;
    // The page's registry rows: night light and the brightness rules.
    std::vector<const SettingEntry*> rows;
    SettingsControlFactory* factory = nullptr;
    Renderer* renderer = nullptr;
    std::string wallpaper; // on the drawn screens
    const BrightnessService* brightness = nullptr;
    std::function<void(const std::string& id, double value)> setBrightness;
    // The screen profiles on this computer.
    std::span<const ColorProfileFile> colorProfiles;
    // Asks for a profile file to add and use on this display.
    std::function<void(std::string target)> addColorProfile;
    // Receives the selected display's brightness slider, when it has one.
    Slider** brightnessSlider = nullptr;
    DisplaysPageState* page = nullptr;
    // A search result's row, which may stand behind "More".
    std::string highlight;
    std::function<void()> rebuild;
  };

  void addSettingsDisplays(Flex& content, const SettingsDisplaysContext& ctx);

  enum class DisplayPlacement : std::uint8_t {
    RightOf,
    LeftOf,
    Above,
    Below,
  };

  struct DisplayLayoutRect {
    std::size_t index = 0;
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    bool active = false; // enabled and draggable; a disabled or held head is a dimmed tile
  };

  // What the user has picked for a display while it changed from `before` to `now`: a computer that turned meanwhile
  // turns the pick with it, unless the pick turns the display itself.
  [[nodiscard]] OutputHeadConfig
  editAfterChange(OutputHeadConfig edit, const OutputHeadConfig& before, const OutputHeadConfig& now);

  // Size in layout coordinates: mode size divided by scale, with width and height swapped for 90 and 270 degree
  // transforms.
  [[nodiscard]] std::pair<int, int> displayLogicalSize(const OutputHead& head, const OutputHeadConfig& config);

  // Like displayLogicalSize, falling back to the head's preferred/first mode and scale 1.0 when unset so a freshly
  // enabled or incomplete head still has a valid box on the canvas and placement controls.
  [[nodiscard]] std::pair<int, int> effectiveDisplayLogicalSize(const OutputHead& head, const OutputHeadConfig& config);

  // Top-left position that puts a display of `size` against the given edge of `anchor`, aligned to its top or left.
  [[nodiscard]] std::pair<int, int> displayPlacementPosition(
      const OutputHeadConfig& anchor, std::pair<int, int> anchorSize, std::pair<int, int> size,
      DisplayPlacement placement
  );

  // Moves `moved` by (dx, dy), snaps to nearby edges/alignments within `snapThreshold`, and pushes out of any overlap
  // with active neighbours: the moved centre picks the neighbour's side, so a drag across a screen lands beside it.
  [[nodiscard]] std::pair<int, int> snapDisplayPosition(
      std::span<const DisplayLayoutRect> rects, const DisplayLayoutRect& moved, int dx, int dy, int snapThreshold = 48
  );

  // Concise display name for compact tiles and switcher pills, trimming corporate suffixes from long EDID makes.
  // What a revert asks for: each display as it was in `previous`, before `tried` was applied. A display that turned
  // with the computer since then stays turned, or the turn would be saved as if it was picked; the displays beside it
  // stay where the turn moved them.
  [[nodiscard]] std::vector<OutputHeadConfig> revertedDisplays(
      std::vector<OutputHeadConfig> previous, const std::vector<OutputHeadConfig>& tried,
      const std::vector<OutputHeadConfig>& current
  );

  [[nodiscard]] std::string shortDisplayName(std::string_view make, std::string_view model, std::string_view fallback);

} // namespace settings
