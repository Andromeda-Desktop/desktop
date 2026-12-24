#pragma once

#include "compositors/settings_control.h"
#include "core/timer_manager.h"
#include "launcher/launcher_provider.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Commands by name ("screenshot", "record", "snap left") and by value ("volume 40", "brightness 60%", "workspace 3").
// The names are the ones Settings > Shortcuts shows, and a row shows the key that runs it.
class CommandProvider : public LauncherProvider {
public:
  // A percentage the shell can set.
  struct Level {
    double value = 0.0;
    double max = 100.0;
  };
  struct Hooks {
    // Runs an action as a shortcut would: "shell:<command>", or a compositor action. False when it was refused.
    std::function<bool(const std::string& action)> run;
    // "volume", "microphone" or "brightness"; nullopt when there is nothing to set.
    std::function<std::optional<Level>(std::string_view id)> level;
    // The compositor's actions and shortcuts; nullptr when it reports none.
    std::function<const SettingsControl*()> compositor;
    // A command that did not run, with its title.
    std::function<void(const std::string& title)> failed;
  };

  explicit CommandProvider(Hooks hooks) : m_hooks(std::move(hooks)) {}

  [[nodiscard]] std::string_view defaultPrefix() const override { return "cmd"; }
  [[nodiscard]] std::string_view id() const override { return "Commands"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "command"; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }
  [[nodiscard]] bool trackUsage() const override { return true; }

  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  [[nodiscard]] std::optional<LauncherResult> resultById(const std::string& id) const override;
  bool activate(const LauncherResult& result) override;
  [[nodiscard]] std::optional<LauncherControl> control(const LauncherResult& result) const override;
  bool setControl(const LauncherResult& result, double value) override;
  void endControl(const LauncherResult& result, bool keep) override;
  void reset() override;

private:
  [[nodiscard]] std::vector<LauncherResult> levels(std::string_view text) const;

  Hooks m_hooks;
  // Set since the launcher opened: the service reports a new level a moment later.
  std::unordered_map<std::string, double> m_set;
  std::optional<double> m_before; // the level Escape puts back
  Timer m_run;
};

namespace launcher {

  // Every word of `query` starts a word of `text`; both folded.
  [[nodiscard]] bool matchesWords(std::string_view query, std::string_view text);
  // An action the launcher lists by name. `key` is its shortcut as the row shows it, "Super Shift S".
  struct Command {
    std::string action;
    std::string title;
    std::string glyph;
    std::string key;
    bool named = true; // false: the title is the compositor's one-line summary, which ranks lower
  };
  // A compositor chord as rows show it: "SUPER+SHIFT+S" is "Super Shift S".
  [[nodiscard]] std::string chordText(std::string_view chord);
  [[nodiscard]] std::vector<Command>
  commands(const std::vector<CompositorAction>& actions, const std::vector<CompositorKeybind>& keybinds);
  [[nodiscard]] std::vector<LauncherResult> commandResults(const std::vector<Command>& commands, std::string_view text);

  // "volume 40%" is the words "volume" and the value 40. A number needs a word before it and nothing after it.
  struct TypedValue {
    std::string words;
    std::optional<double> value;
  };
  [[nodiscard]] TypedValue typedValue(std::string_view text);
} // namespace launcher
