#pragma once

#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/stats_value_rows.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Flex;
class Node;
class Renderer;

namespace settings {

  // How games look and feel on every display: whole pictures, each frame at once, or fewer frames for less heat.
  enum class GameFeel { Smooth, Fast, Cool };

  struct SettingsGamesContext {
    struct Game {
      std::string appId;
      std::string title;
      std::string limit; // of its own: "off" or a number; empty: like all games
      std::optional<bool> tearing; // of its own: fast or smooth; unset: like all games
      bool showFps = false;
    };

    float scale = 1.0F;
    OpenPart parts;
    Renderer* renderer = nullptr;
    std::optional<GameFeel> feel; // none until the displays have said
    std::function<void(GameFeel)> setFeel;
    std::string onNow;   // what the compositor reports is in force, not what was asked for; empty: it says nothing
    std::string refused; // why the displays turned a choice down
    std::optional<StatsValueRows> values; // none without the stats in a bar
    std::string toolsChord;               // of the game tools; empty: no key
    std::function<void()> openShortcuts;
    std::vector<Game> games; // the last played first
    std::function<void(const std::string& appId, const std::string& limit)> setLimit;
    std::function<void(const std::string& appId)> forget;
    std::function<void()> add; // picks an app that counts as a game; empty: the compositor keeps no rules
    std::string addFailed;     // why the compositor turned a change to its rules down
    // Kept as the app's window rule; empty when the compositor keeps none.
    std::function<void(const std::string& appId, std::optional<bool> tearing)> setTearing;
    std::function<void(const std::string& appId, bool on)> setShowFps;
    std::function<std::unique_ptr<Node>(const std::string& appId, float size)> icon; // null for none
  };

  // The Games page: how games feel as pictures, each game's frame limit, then the tools key and what the bar shows.
  void addSettingsGames(Flex& content, const SettingsGamesContext& ctx);

} // namespace settings
