#pragma once

#include "config/config.h"
#include "config/managed_settings.h"
#include "protocols/toml.h"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace andromeda {

  // How a settings app tells one app's windows how to open, and lists every window rule. An app's rule is a
  // [[window_rule]] in the settings file whose match is only app_id = "^<id>$" and which sets only what is below;
  // rules from the user's own files are listed, never written.

  // The pattern that matches exactly `appId`.
  [[nodiscard]] std::string appIdPattern(std::string_view appId);
  // The one app id `pattern` matches, for a pattern that spells one out between ^ and $; nullopt for any other.
  [[nodiscard]] std::optional<std::string> exactAppId(std::string_view pattern);

  // What a rule sets, by name:
  //   workspace (position, or name as text), output, floating, pinned, fullscreen, maximize, width, height (pixels,
  //   while floating), x, y, anchor (a default_position), opacity, game, tearing,
  //   show_fps
  using WindowRuleSettings = std::map<std::string, ManagedSettingValue>;

  struct WindowRuleToml {
    std::optional<toml::table> rule; // the keys beside `match`
    std::string error;               // set when rule is empty
  };
  // The [[window_rule]] keys for `settings`; an error names the setting that is unknown, of the wrong type, or out of
  // range.
  [[nodiscard]] WindowRuleToml windowRuleToml(const WindowRuleSettings& settings);

  // The app id of a rule in the settings file that saveManagedWindowRule wrote; nullopt for any other rule.
  [[nodiscard]] std::optional<std::string> managedWindowRuleApp(const toml::table& rule);

  struct WindowRuleEntry {
    std::vector<std::string> apps; // the app ids it names, when it names apps one by one
    std::string pattern;           // its app id patterns joined with "|", when it does not; empty matches every app
    WindowRuleSettings settings;
    bool conditional = false; // it also selects on a title or a state
    bool more = false;        // it sets something WindowRuleSettings has no name for
    std::string file;         // empty for an app's rule from a settings app, which saveManagedWindowRule replaces
    int line = 0;
  };
  // The window rules in effect, in order, but for those of the config files Andromeda ships and the per-app CPU rules.
  [[nodiscard]] std::vector<WindowRuleEntry> windowRuleEntries(const Config& config, const std::filesystem::path& root);

} // namespace andromeda
