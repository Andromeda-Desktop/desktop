#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// What a window rule sets, as far as Settings and the window menu can say it. The compositor's docs name each one:
// compositor/docs/user/window-rules.md.
struct WindowRuleSettings {
  std::optional<std::int32_t> workspace; // by position, from 1
  std::string workspaceName;             // by name instead, when not empty
  std::string output;
  std::optional<bool> floating;
  std::optional<bool> pinned;
  std::optional<bool> fullscreen;
  std::optional<bool> maximize;
  std::optional<std::int32_t> width; // while floating
  std::optional<std::int32_t> height;
  struct Position {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::string anchor = "top_left";
    bool operator==(const Position&) const = default;
  };
  std::optional<Position> position; // from an edge or corner of the space windows have on their display
  std::optional<double> opacity;
  std::optional<bool> game;
  std::optional<bool> tearing; // each frame as soon as it is drawn, or whole pictures; unset: as the display and app say
  std::optional<bool> showFps;

  [[nodiscard]] bool empty() const { return *this == WindowRuleSettings{}; }
  bool operator==(const WindowRuleSettings&) const = default;
};

struct WindowRuleInfo {
  std::vector<std::string> apps; // the app ids it names
  std::string pattern;           // or the pattern they match, when it does not name them one by one
  WindowRuleSettings settings;
  bool conditional = false; // it looks at more than the app: a title, a state
  bool more = false;        // it sets more than `settings` can say
  std::string file;         // empty for a rule from Settings or the window menu
  std::int32_t line = 0;

  bool operator==(const WindowRuleInfo&) const = default;
};
