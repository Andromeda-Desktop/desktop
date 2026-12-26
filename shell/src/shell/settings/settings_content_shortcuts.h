#pragma once

#include "compositors/settings_control.h"

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class Flex;
class Node;
struct DesktopEntry;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  // Page state kept between rebuilds: the selected category, the search or press lookup, and the add form.
  struct ShortcutDraft {
    std::string category = "apps";
    bool pressMode = false;
    std::string query;
    std::string pressChord;
    bool adding = false;
    bool addCommand = false; // Custom: run a command instead of opening an app.
    std::string addQuery;
    std::string addAction; // Full compositor action, "spawn:<cmd>" or "<action>[:<arg>]".
    std::string addTitle;
    std::string addCommandText;
    std::string chord;
  };

  struct SettingsShortcutsContext {
    float scale = 1.0F;
    std::vector<const SettingEntry*> rows; // the part's
    SettingsControlFactory* factory = nullptr;
    const SettingsControl* compositor = nullptr;
    ShortcutDraft& draft;
    // Chord of the row recording a replacement, or one of the k*Row ids below; empty when none records.
    const std::string& recordingRow;
    std::span<const DesktopEntry> entries;
    // An app icon of `size` px for the entry; null when it has none.
    std::function<std::unique_ptr<Node>(const DesktopEntry&, float size)> appIcon;
    std::function<void(std::string chord, std::string action)> bind;
    // Starts recording for `row`; the compositor reports the chord to `onCaptured`, empty when cancelled.
    std::function<void(std::string row, std::function<void(std::string)> onCaptured)> record;
    std::function<void()> cancelRecording;
    std::function<void()> requestRebuild;
  };

  inline constexpr std::string_view kDraftChordRow = "\n";
  inline constexpr std::string_view kPressChordRow = "\n?";

  void addSettingsShortcuts(Flex& content, const SettingsShortcutsContext& ctx);

  // The name the page shows for an action of the compositor or of this shell; nullopt for a command of the user's own
  // and for an action the compositor does not know.
  [[nodiscard]] std::optional<std::string>
  shortcutActionTitle(std::string_view action, std::span<const CompositorAction> actions);

} // namespace settings
