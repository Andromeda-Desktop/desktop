#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What Settings offers for each touchpad gesture, over the compositor's gestures.<slot> settings
// (compositor/docs/user/input.md, "Gestures"). No UI and no config access, so it can be tested alone.
namespace settings::gestures {

  // A gesture and its two ways, the one toward the start (left, up, closing) first.
  struct Slot {
    std::string_view id;
    std::array<std::string_view, 2> ways;
    std::array<std::string_view, 2> glyphs;
    std::size_t fingers = 3;
  };
  inline constexpr std::array<Slot, 5> kSlots{{
      {"three_horizontal", {"left", "right"}, {"arrow-left", "arrow-right"}, 3},
      {"three_vertical", {"up", "down"}, {"arrow-up", "arrow-down"}, 3},
      {"four_horizontal", {"left", "right"}, {"arrow-left", "arrow-right"}, 4},
      {"four_vertical", {"up", "down"}, {"arrow-up", "arrow-down"}, 4},
      {"four_pinch", {"in", "out"}, {"arrows-minimize", "arrows-maximize"}, 4},
  }};

  // One choice for both ways, or Own: an action for each.
  enum class Use : std::uint8_t { Workspaces, Windows, Overview, Volume, Brightness, Nothing, Own };

  // A gesture's settings as the compositor has them.
  struct State {
    std::string use;
    std::array<std::string, 2> actions;
    bool repeat = false;
  };

  // Setting names under gestures.<slot>, and their new values; an empty value takes one back.
  using Writes = std::vector<std::pair<std::string, std::string>>;

  // The choices of a gesture, as its menu lists them; never Own.
  [[nodiscard]] std::span<const Use> uses(const Slot& slot);
  // What the gesture does now. `workspacesHorizontal` settles "auto".
  [[nodiscard]] Use shown(const Slot& slot, const State& state, bool workspacesHorizontal);
  [[nodiscard]] Writes choose(const Slot& slot, Use use);
  // Gives each way its own action, starting from what the gesture does now.
  [[nodiscard]] Writes split(const Slot& slot, const State& state, bool workspacesHorizontal);
  [[nodiscard]] Writes chooseAction(const Slot& slot, const State& state, std::size_t way, std::string_view action);
  // Back to the built-in use.
  [[nodiscard]] Writes reset(const Slot& slot);

  // The actions a way offers without searching for one.
  [[nodiscard]] std::span<const std::string_view> commonActions();

} // namespace settings::gestures
