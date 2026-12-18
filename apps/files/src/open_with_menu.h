#pragma once

#include "ui/controls/context_menu.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Flex;

// The one owner of how Files shows and changes the app a file type opens with: the Open With and Always Open With
// menu rows (right-click, details pane, Get Info) and the scope words the Open With sheet repeats.
namespace open_with {

  inline constexpr std::string_view kDefaultAppCommand = "default.app:"; // + desktop id without ".desktop"
  inline constexpr std::string_view kOpenAppCommand = "open.app:";       // + desktop id without ".desktop"
  inline constexpr std::string_view kAlwaysOtherCommand = "open-with.always";

  struct DefaultApp {
    std::string id; // desktop id without ".desktop"
    std::string name;
    std::string iconFile; // "" = none found
  };

  [[nodiscard]] std::string withoutDesktop(std::string id);
  // The app that opens `contentType` now, none when no app does.
  [[nodiscard]] std::optional<DefaultApp> defaultApp(std::string_view contentType);
  // What a type is called in the plural: "videos", "PDF documents"; a type of no kind: "“ZIP archive” files".
  [[nodiscard]] std::string kindNoun(std::string_view contentType);
  // "All videos", "All “ZIP archive” files": what a default for this type changes.
  [[nodiscard]] std::string scopeLabel(std::string_view contentType);
  // scopeLabel() and the extensions it covers for `desktopId`: "All videos · MP4, MKV, WebM and 7 more".
  [[nodiscard]] std::string scopeSummary(std::string_view contentType, const std::string& desktopId);

  // Open With › rows: the apps for the type, the default first and marked; each runs kOpenAppCommand + id. Appends
  // the commands to `ids`; an entry's id is its index + 1.
  [[nodiscard]] std::vector<ContextMenuControlEntry> openRows(std::string_view contentType, std::vector<std::string>& ids);
  // Always Open With › rows: the scope header, the same apps with the default checked (kDefaultAppCommand + id), and
  // Other App… (kAlwaysOtherCommand).
  [[nodiscard]] std::vector<ContextMenuControlEntry> alwaysRows(std::string_view contentType, std::vector<std::string>& ids);

  // The "Opens with" pop-up button of the details pane and Get Info (mockup .popb): app icon, name, chevron; "Choose…"
  // without a default. A click calls `open` with the scene point under the button's lower left corner.
  // `maxWidth` (scaled px) bounds the button; the name ellipsizes.
  [[nodiscard]] std::unique_ptr<Flex> popupButton(const std::optional<DefaultApp>& app, float scale, float maxWidth,
                                                        std::function<void(float sceneX, float sceneY)> open);

} // namespace open_with
