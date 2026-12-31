#include "config/window_rule_settings.h"

#include "settings/keybind_parse.h"
#include "settings/window_position.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <format>
#include <type_traits>
#include <utility>
#include <variant>

namespace andromeda {

  namespace {
    constexpr int64_t kMaxSizePx = 100000;

    // The keys windowRuleToml writes: what a rule may hold beside `match` and still be an app's rule from a settings
    // app.
    constexpr std::array<std::string_view, 12> kRuleKeys = {
        "default_workspace", "default_output",   "default_floating",         "default_pinned", "default_fullscreen",
        "default_maximize",  "default_position", "default_floating_size_px", "opacity",        "game",
        "tearing",           "show_fps",
    };

    constexpr std::array<std::pair<std::string_view, std::string_view>, 7> kFlags = {{
        {"floating", "default_floating"},
        {"pinned", "default_pinned"},
        {"fullscreen", "default_fullscreen"},
        {"maximize", "default_maximize"},
        {"game", "game"},
        {"tearing", "tearing"},
        {"show_fps", "show_fps"},
    }};

    template <typename T> void put(WindowRuleSettings& out, const char* key, const std::optional<T>& value) {
      if (!value) {
        return;
      }
      if constexpr (std::is_same_v<T, int>) {
        out.emplace(key, static_cast<int64_t>(*value));
      } else {
        out.emplace(key, *value);
      }
    }

    WindowRuleSettings settingsOf(const WindowRule& rule) {
      WindowRuleSettings out;
      if (rule.defaultWorkspace) {
        if (const auto* index = std::get_if<WorkspaceIndex>(&*rule.defaultWorkspace)) {
          out.emplace("workspace", static_cast<int64_t>(index->value));
        } else {
          out.emplace("workspace", std::get<WorkspaceName>(*rule.defaultWorkspace).value);
        }
      }
      put(out, "output", rule.defaultOutput);
      put(out, "floating", rule.defaultFloating);
      put(out, "pinned", rule.defaultPinned);
      put(out, "fullscreen", rule.defaultFullscreen);
      put(out, "maximize", rule.defaultMaximize);
      put(out, "width", rule.defaultFloatingWidthPx);
      put(out, "height", rule.defaultFloatingHeightPx);
      put(out, "opacity", rule.opacity);
      put(out, "game", rule.game);
      put(out, "tearing", rule.allowTearing);
      put(out, "show_fps", rule.showFps);
      if (rule.defaultPosition) {
        out.emplace("x", static_cast<int64_t>(rule.defaultPosition->x));
        out.emplace("y", static_cast<int64_t>(rule.defaultPosition->y));
        out.emplace("anchor", std::string(windowPositionAnchorName(rule.defaultPosition->anchor)));
      }
      return out;
    }

    // `rule` without its app ids and without what settingsOf names: what is left is what a settings app cannot say.
    WindowRule beyondSettings(WindowRule rule) {
      rule.appIdPatterns = {};
      rule.defaultWorkspace.reset();
      rule.defaultOutput.reset();
      rule.defaultFloating.reset();
      rule.defaultPinned.reset();
      rule.defaultFullscreen.reset();
      rule.defaultMaximize.reset();
      rule.defaultFloatingWidthPx.reset();
      rule.defaultFloatingHeightPx.reset();
      rule.defaultPosition.reset();
      rule.opacity.reset();
      rule.game.reset();
      rule.allowTearing.reset();
      rule.showFps.reset();
      return rule;
    }

    // Moves every selector but the app ids out of `rule`; true when there was one.
    bool takeConditions(WindowRule& rule) {
      WindowRule before = rule;
      rule.titlePatterns = {};
      rule.xdgTagPatterns = {};
      rule.matchContentType.reset();
      rule.matchLayouts.clear();
      rule.matchFocused.reset();
      rule.matchFloating.reset();
      rule.matchMaximizedToEdges.reset();
      rule.matchPinned.reset();
      rule.matchScratchpad.reset();
      rule.matchAlone.reset();
      rule.matchOnlyWindow.reset();
      rule.matchDialog.reset();
      rule.matchCastTarget.reset();
      rule.matchAtStartup.reset();
      return !(before == rule);
    }
  } // namespace

  std::string appIdPattern(std::string_view appId) {
    std::string out = "^";
    for (const char c : appId) {
      if (std::string_view(".^$|()[]{}*+?\\").contains(c)) {
        out += '\\';
      }
      out += c;
    }
    return out + "$";
  }

  std::optional<std::string> exactAppId(std::string_view pattern) {
    if (pattern.size() < 3 || !pattern.starts_with('^') || !pattern.ends_with('$')) {
      return std::nullopt;
    }
    pattern = pattern.substr(1, pattern.size() - 2);
    std::string id;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
      const char c = pattern[i];
      if (c == '\\') {
        // An escaped letter or digit is a class or a back reference, not itself.
        if (++i == pattern.size() || std::isalnum(static_cast<unsigned char>(pattern[i])) != 0) {
          return std::nullopt;
        }
        id += pattern[i];
      } else if (c == '[') {
        // One character in brackets, as in org[.]example.
        if (i + 2 >= pattern.size() || pattern[i + 2] != ']' || std::string_view("^\\[]").contains(pattern[i + 1])) {
          return std::nullopt;
        }
        id += pattern[i + 1];
        i += 2;
      } else if (std::string_view("^$|()]{}*+?").contains(c)) {
        return std::nullopt;
      } else {
        // An unescaped dot is almost always meant as a dot, and it does match one.
        id += c;
      }
    }
    return id;
  }

  WindowRuleToml windowRuleToml(const WindowRuleSettings& settings) {
    toml::table rule;
    toml::table size;
    toml::table position;
    const auto fail = [](std::string_view key, std::string_view expected) {
      return WindowRuleToml{.rule = std::nullopt, .error = std::format("{} needs {}", key, expected)};
    };
    for (const auto& [key, value] : settings) {
      const auto* number = std::get_if<int64_t>(&value);
      const auto* words = std::get_if<std::string>(&value);
      const auto within = [number](int64_t low, int64_t high) {
        return number != nullptr && *number >= low && *number <= high;
      };
      if (const auto* flag = std::ranges::find(kFlags, key, &std::pair<std::string_view, std::string_view>::first);
          flag != kFlags.end()) {
        const auto* on = std::get_if<bool>(&value);
        if (on == nullptr) {
          return fail(key, "true or false");
        }
        rule.insert_or_assign(flag->second, *on);
      } else if (key == "workspace") {
        if (within(1, static_cast<int64_t>(kMaxWorkspaces))) {
          rule.insert_or_assign("default_workspace", *number);
        } else if (words != nullptr && !words->empty()) {
          rule.insert_or_assign("default_workspace", *words);
        } else {
          return fail(key, "a position or a name");
        }
      } else if (key == "output") {
        if (words == nullptr || words->empty()) {
          return fail(key, "a name");
        }
        rule.insert_or_assign("default_output", *words);
      } else if (key == "width" || key == "height") {
        if (!within(1, kMaxSizePx)) {
          return fail(key, std::format("pixels from 1 to {}", kMaxSizePx));
        }
        size.insert_or_assign(key, *number);
      } else if (key == "x" || key == "y") {
        if (!within(-kMaxSizePx, kMaxSizePx)) {
          return fail(key, std::format("pixels from {} to {}", -kMaxSizePx, kMaxSizePx));
        }
        position.insert_or_assign(key, *number);
      } else if (key == "anchor") {
        if (words == nullptr || !windowPositionAnchorFromName(*words)) {
          return fail(key, "an edge or corner");
        }
        position.insert_or_assign(key, *words);
      } else if (key == "opacity") {
        const auto* share = std::get_if<double>(&value);
        if (share == nullptr || !(*share >= 0.0 && *share <= 1.0)) {
          return fail(key, "a share from 0.0 to 1.0");
        }
        rule.insert_or_assign("opacity", *share);
      } else {
        return WindowRuleToml{.rule = std::nullopt, .error = std::format("no window setting {}", key)};
      }
    }
    if (!position.empty()) {
      if (!position.contains("x") || !position.contains("y")) {
        return fail("a position", "x and y");
      }
      rule.insert_or_assign("default_position", std::move(position));
    }
    if (!size.empty()) {
      rule.insert_or_assign("default_floating_size_px", std::move(size));
    }
    return WindowRuleToml{.rule = std::move(rule), .error = {}};
  }

  std::optional<std::string> managedWindowRuleApp(const toml::table& rule) {
    const toml::table* match = rule["match"].as_table();
    if (match == nullptr || match->size() != 1 || rule.size() < 2) {
      return std::nullopt;
    }
    const std::optional<std::string> pattern = (*match)["app_id"].value<std::string>();
    if (!pattern) {
      return std::nullopt;
    }
    for (const auto& [key, value] : rule) {
      if (key.str() != "match" && std::ranges::find(kRuleKeys, key.str()) == kRuleKeys.end()) {
        return std::nullopt;
      }
    }
    const std::optional<std::string> id = exactAppId(*pattern);
    return id && appIdPattern(*id) == *pattern ? id : std::nullopt;
  }

  std::vector<WindowRuleEntry> windowRuleEntries(const Config& config, const std::filesystem::path& root) {
    const std::string settingsFile = managedSettingsFile(root).string();
    std::vector<WindowRuleEntry> out;
    for (const WindowRule& rule : config.windowRules) {
      if (shippedConfigFile(rule.file)) {
        continue;
      }
      WindowRule rest = beyondSettings(rule);
      WindowRuleEntry entry;
      entry.settings = settingsOf(rule);
      entry.file = rule.file;
      entry.line = rule.line;
      entry.conditional = takeConditions(rest);
      const bool cpuRule = rest.qos.has_value();
      rest.qos.reset();
      const bool other = !(rest == WindowRule{});
      if (rule.appIdPatterns.constrains()) {
        for (const std::string& pattern : rule.appIdPatterns.patterns) {
          if (const std::optional<std::string> id = exactAppId(pattern)) {
            entry.apps.push_back(*id);
          }
          entry.pattern += (entry.pattern.empty() ? "" : "|") + pattern;
        }
        if (entry.apps.size() == rule.appIdPatterns.patterns.size()) {
          entry.pattern.clear();
        } else {
          entry.apps.clear();
        }
      }
      if (rule.file == settingsFile) {
        if (cpuRule && entry.settings.empty() && !other && !entry.conditional) {
          continue; // Settings > Battery lists these.
        }
        if (entry.apps.size() == 1
            && !cpuRule
            && !other
            && !entry.conditional
            && appIdPattern(entry.apps.front()) == rule.appIdPatterns.patterns.front()) {
          entry.file.clear();
          entry.line = 0;
        }
      }
      entry.more = other || cpuRule;
      out.push_back(std::move(entry));
    }
    return out;
  }

} // namespace andromeda
