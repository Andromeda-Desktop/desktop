#include "shell/settings/gesture_choices.h"

#include <algorithm>
#include <optional>

namespace settings::gestures {
  namespace {

    constexpr std::string_view kNothing = "none";

    struct Named {
      Use use;
      std::string_view value;
    };
    constexpr std::array<Named, 4> kUses{{
        {Use::Workspaces, "workspaces"},
        {Use::Windows, "windows"},
        {Use::Overview, "overview"},
        {Use::Nothing, "none"},
    }};

    bool sideways(const Slot& slot) { return slot.ways[0] == "left"; }
    bool pinch(const Slot& slot) { return slot.ways[0] == "in"; }

    // Louder and brighter are up and to the right.
    std::optional<std::array<std::string, 2>> levelActions(const Slot& slot, Use use) {
      const std::string name = use == Use::Volume ? "volume" : use == Use::Brightness ? "brightness" : "";
      if (name.empty() || pinch(slot)) {
        return std::nullopt;
      }
      std::array<std::string, 2> actions{"shell:" + name + "-down", "shell:" + name + "-up"};
      if (!sideways(slot)) {
        std::swap(actions[0], actions[1]);
      }
      return actions;
    }

    // What each way of a use comes to when it has to be an action.
    std::array<std::string, 2> asActions(const Slot& slot, const State& state, Use use) {
      switch (use) {
      case Use::Workspaces:
        return {"workspace-previous", "workspace-next"};
      case Use::Windows:
        return {"window-focus-previous", "window-focus-next"};
      case Use::Overview:
        return {"overview-toggle", "overview-toggle"};
      case Use::Volume:
      case Use::Brightness:
        return *levelActions(slot, use);
      case Use::Own:
        return state.actions;
      case Use::Nothing:
        break;
      }
      return {std::string(kNothing), std::string(kNothing)};
    }

    // An action that is worth running again as the fingers go on.
    bool steps(std::string_view action) {
      return action.starts_with("shell:volume-up") || action.starts_with("shell:volume-down")
          || action.starts_with("shell:brightness-");
    }

    Writes own(const Slot& slot, const std::array<std::string, 2>& actions) {
      const auto still = [](const std::string& action) { return action.empty() || action == kNothing; };
      // Repeating holds for both ways, so an action that must run once keeps the other from repeating.
      const bool repeat = std::ranges::any_of(actions, steps)
          && std::ranges::all_of(actions, [&](const std::string& action) { return still(action) || steps(action); });
      Writes writes{{"use", "actions"}};
      for (std::size_t way = 0; way < actions.size(); ++way) {
        writes.emplace_back(slot.ways[way], still(actions[way]) ? std::string(kNothing) : actions[way]);
      }
      writes.emplace_back("repeat", repeat ? "true" : "false");
      return writes;
    }

  } // namespace

  std::span<const Use> uses(const Slot& slot) {
    static constexpr std::array kSideways{Use::Workspaces, Use::Windows, Use::Volume, Use::Brightness, Use::Nothing};
    static constexpr std::array kUpDown{Use::Workspaces, Use::Windows,    Use::Overview,
                                        Use::Volume,     Use::Brightness, Use::Nothing};
    static constexpr std::array kPinch{Use::Overview, Use::Nothing};
    if (pinch(slot)) {
      return kPinch;
    }
    return sideways(slot) ? std::span<const Use>(kSideways) : std::span<const Use>(kUpDown);
  }

  Use shown(const Slot& slot, const State& state, bool workspacesHorizontal) {
    if (state.use == "actions") {
      for (const Use use : {Use::Volume, Use::Brightness}) {
        if (state.repeat && levelActions(slot, use) == state.actions) {
          return use;
        }
      }
      return Use::Own;
    }
    if (const auto it = std::ranges::find(kUses, state.use, &Named::value); it != kUses.end()) {
      return it->use;
    }
    if (slot.fingers == 4) {
      return sideways(slot) ? Use::Nothing : Use::Overview;
    }
    return sideways(slot) == workspacesHorizontal ? Use::Workspaces : Use::Windows;
  }

  Writes choose(const Slot& slot, Use use) {
    if (const auto actions = levelActions(slot, use)) {
      return own(slot, *actions);
    }
    const auto it = std::ranges::find(kUses, use, &Named::use);
    // The ways have no actions of their own any more.
    return {
        {"use", std::string(it != kUses.end() ? it->value : "auto")},
        {std::string(slot.ways[0]), ""},
        {std::string(slot.ways[1]), ""},
        {"repeat", ""},
    };
  }

  Writes split(const Slot& slot, const State& state, bool workspacesHorizontal) {
    return own(slot, asActions(slot, state, shown(slot, state, workspacesHorizontal)));
  }

  Writes chooseAction(const Slot& slot, const State& state, std::size_t way, std::string_view action) {
    std::array<std::string, 2> actions = state.actions;
    actions[way] = action;
    return own(slot, actions);
  }

  Writes reset(const Slot& slot) { return choose(slot, Use::Own); }

  std::span<const std::string_view> commonActions() {
    static constexpr auto kActions = std::to_array<std::string_view>({
        "none",
        "shell:panel-toggle launcher",
        "overview-toggle",
        "shell:window-switcher",
        "workspace-toggle-show-desktop",
        "shell:panel-toggle control-center",
        "workspace-previous",
        "workspace-next",
        "window-focus-previous",
        "window-focus-next",
        "shell:volume-up",
        "shell:volume-down",
        "shell:brightness-up",
        "shell:brightness-down",
        "shell:media toggle",
        "shell:media next",
        "shell:media previous",
    });
    return kActions;
  }

} // namespace settings::gestures
