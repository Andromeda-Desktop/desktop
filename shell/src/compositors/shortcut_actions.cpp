#include "compositors/shortcut_actions.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <map>

namespace settings {

  std::string_view actionName(std::string_view action) { return action.substr(0, action.find(':')); }

  std::string_view actionArgument(std::string_view action) {
    const std::size_t colon = action.find(':');
    return colon == std::string_view::npos ? std::string_view{} : action.substr(colon + 1);
  }

  std::string firstWord(std::string_view text) {
    const std::size_t start = text.find_first_not_of(' ');
    if (start == std::string_view::npos) {
      return {};
    }
    const std::size_t end = text.find(' ', start);
    return std::string(text.substr(start, end == std::string_view::npos ? end : end - start));
  }

  // "screenshot-region" reads as "Screenshot region".
  std::string humanize(std::string_view verb) {
    std::string text(verb);
    std::ranges::replace(text, '-', ' ');
    if (!text.empty()) {
      text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
    }
    return text;
  }

  // A desktop-shell command: the argument of shell:, or a spawn of "andromeda-shell msg ..." (or the old "noctalia msg ...").
  std::optional<std::string> shellCommand(std::string_view action) {
    const std::string_view name = actionName(action);
    const std::string_view argument = actionArgument(action);
    if (name == "shell") {
      return std::string(argument);
    }
    if (name != "spawn") {
      return std::nullopt;
    }
    for (const std::string_view msg : {std::string_view("andromeda-shell msg "), std::string_view("noctalia msg ")}) {
      if (argument.starts_with(msg)) {
        return std::string(argument.substr(msg.size()));
      }
    }
    return std::nullopt;
  }

  std::string shellTitle(std::string_view command) {
    const std::string verb = firstWord(command);
    std::string_view rest = command.substr(std::min(command.size(), verb.size()));
    rest.remove_prefix(std::min(rest.size(), rest.find_first_not_of(' ')));
    if (verb == "panel-toggle" || verb == "panel-open") {
      static const std::map<std::string, std::string, std::less<>> kPanels{
          {"launcher", "Launcher"},         {"clipboard", "Clipboard"},
          {"control-center", "Control Center"}, {"notifications", "Notifications"},
          {"notification-center", "Notifications"},
          {"session", "Power Menu"},        {"wallpaper", "Wallpaper"},
          {"shelf", "Files Shelf"},
          {"live", "Everything Live"},
          {"stats", "Computer Stats"},
          {"display-mode", "Display Mode"},
          {"quick-capture", "Quick Capture"},
      };
      const std::string panel = firstWord(rest);
      if (panel == "launcher" && rest.find("/emo") != std::string_view::npos) {
        return "Emoji";
      }
      const auto it = kPanels.find(panel);
      return it != kPanels.end() ? it->second : humanize(panel);
    }
    if (verb == "launcher-run") {
      // "launcher-run Files /home/me/Notes" reads as "Notes", a setting as the end of its key.
      const std::size_t space = rest.find(' ');
      std::string_view id = space == std::string_view::npos ? rest : rest.substr(space + 1);
      id.remove_prefix(id.find_last_of("/.:") == std::string_view::npos ? 0 : id.find_last_of("/.:") + 1);
      std::string name(id);
      std::ranges::replace(name, '_', ' ');
      return humanize(name);
    }
    if (verb == "session") {
      return rest == "lock" ? "Lock Screen" : humanize(rest);
    }
    if (verb == "settings-toggle" || verb == "settings-open") {
      return "Settings";
    }
    if (verb == "activity-open") {
      return "Activity";
    }
    if (verb == "osd-undo") {
      return "Undo On-Screen Change";
    }
    if (verb == "default-app-open") {
      return rest == "files" ? "Files" : humanize(rest);
    }
    static const std::map<std::string_view, std::string_view> kNames{
        {"screenshot", "Screenshot"},
        {"screenshot-region", "Screenshot of an Area"},    {"screenshot-fullscreen", "Screenshot of the Screen"},
        {"screenshot-window", "Screenshot of a Window"},   {"screenshot-annotate", "Screenshot and Annotate"},
        {"screen-record-toggle", "Record the Screen"},     {"volume-up", "Volume Up"},
        {"volume-down", "Volume Down"},                    {"volume-mute", "Mute"},
        {"mic-mute", "Mute Microphone"},                   {"media toggle", "Play or Pause"},
        {"media next", "Next Track"},                      {"media previous", "Previous Track"},
        {"brightness-up", "Brightness Up"},                {"brightness-down", "Brightness Down"},
        {"window-switcher", "Window Switcher"},            {"report-save", "Save What Just Happened"},
        {"game-tools", "Game Tools"},
        {"read-aloud", "Read Aloud"},
        {"captions-toggle", "Live Captions"},              {"dictate-toggle", "Voice Typing"},
        {"focus-shell", "Focus the System Bar and Dock"},   {"copy-text", "Copy Text from the Screen"},
        {"on-screen-keyboard-toggle", "On-Screen Keyboard"},
    };
    if (const auto named = kNames.find(command); named != kNames.end()) {
      return std::string(named->second);
    }
    std::string title = humanize(verb);
    if (!rest.empty() && verb == "media") {
      title += " " + std::string(rest);
    }
    return title;
  }

  std::string_view shellCategory(std::string_view command, std::string_view chord) {
    if (command.starts_with("default-app-open")) {
      return "apps";
    }
    if (command.starts_with("screenshot") || command.starts_with("screen-record") || command.starts_with("annotate")
        || command.starts_with("copy-text")) {
      return "screenshots";
    }
    static constexpr std::array<std::string_view, 6> kMedia{
        "volume-", "brightness-", "media", "mic-", "keyboard-backlight", "osd",
    };
    if (chord.starts_with("XF86") || std::ranges::any_of(kMedia, [&](std::string_view p) {
          return command.starts_with(p);
        })) {
      return "media";
    }
    return "shell";
  }

  std::string_view actionCategory(std::string_view name) {
    if (name.starts_with("workspace-") || name.starts_with("output-") || name.starts_with("overview")
        || name.starts_with("scratchpad") || name.starts_with("window-move-to-workspace")) {
      return "workspaces";
    }
    if (name.starts_with("window-") || name.starts_with("column-") || name.starts_with("layout-")) {
      return "windows";
    }
    return "shell";
  }

  std::span<const std::string_view> shellActions() {
    static constexpr std::array<std::string_view, 36> kShell{
        "panel-toggle launcher",       "panel-toggle launcher /emo",  "panel-toggle clipboard",
        "panel-toggle control-center", "panel-toggle notification-center", "panel-toggle session",
        "panel-open wallpaper",        "settings-open",               "activity-open",
        "window-switcher",             "session lock",                "screenshot",
        "screenshot-region",
        "screenshot-fullscreen",       "screenshot-window",           "screenshot-annotate",
        "screen-record-toggle",        "volume-up",                   "volume-down",
        "volume-mute",                 "mic-mute",                    "media toggle",
        "media next",                  "media previous",              "brightness-up",
        "brightness-down",            "panel-toggle shelf",          "panel-toggle live",
        "report-save",                "game-tools",                  "read-aloud",
        "captions-toggle",             "dictate-toggle",              "focus-shell",
        "copy-text",                  "on-screen-keyboard-toggle",
    };
    return kShell;
  }

} // namespace settings
