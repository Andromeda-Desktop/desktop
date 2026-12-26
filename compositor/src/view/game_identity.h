#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace andromeda {

  // What is known about a window that fills a screen. Pure: the caller reads the process and the desktop entry.
  struct GameFacts {
    std::optional<bool> rule{};    // window rule `game`: the user's word, over everything else
    bool contentTypeGame = false;  // the client said so (wp_content_type_v1), as Proton does on Wayland
    std::string_view appId{};      // xdg app_id or X11 class
    bool launchedAsGame = false;   // launchEnvironmentIsGame()
    bool desktopEntryGame = false; // categoriesAreGame()
  };
  [[nodiscard]] bool isGame(const GameFacts& facts);

  // A game store or launcher. It has the Game category and starts games, but is none itself.
  [[nodiscard]] bool isGameLauncher(std::string_view appId);

  // Whether a process environment (/proc/<pid>/environ, NUL separated) holds what Steam, Lutris, Heroic or umu set for
  // the games they start. It covers native Linux games, whose window class says nothing.
  [[nodiscard]] bool launchEnvironmentIsGame(std::string_view environment);

  // `Categories` of a desktop entry ("Game;ActionGame;") names the Game category.
  [[nodiscard]] bool categoriesAreGame(std::string_view categories);

  // Reads /proc/<pid>/environ and answers launchEnvironmentIsGame; false for a process that is gone or not ours.
  [[nodiscard]] bool processLaunchedAsGame(int pid);

  // Reads the desktop entry named after the app id and answers categoriesAreGame; false without one.
  [[nodiscard]] bool desktopEntryIsGame(std::string_view appId);

} // namespace andromeda
