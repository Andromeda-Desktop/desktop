#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

// The trail of what the user did, in the log files: a wrong behaviour that crashes nothing is traced from the shortcut,
// command or press that came before it. A line names the action and never what it was given: commands carry search
// text, file names and messages.
namespace andromeda::trail {

  // A shell command line as the log shows it: the verb, then the words that can only be a number or one of a panel's
  // own names. "…" stands for words left out: "panel-open launcher tax return" gives "panel-open launcher …".
  [[nodiscard]] inline std::string commandName(std::string_view command) {
    constexpr std::array<std::string_view, 4> kNamedArgument = {
        "panel-", "power-overlay", "settings-open", "window-switcher"
    };
    const auto next = [&command] {
      command.remove_prefix(std::min(command.find_first_not_of(' '), command.size()));
      const std::string_view word = command.substr(0, command.find(' '));
      command.remove_prefix(word.size());
      return word;
    };
    const std::string_view verb = next();
    std::string out(verb);
    bool named = std::ranges::any_of(kNamedArgument, [verb](std::string_view known) { return verb.starts_with(known); });
    for (std::string_view word = next(); !word.empty(); word = next()) {
      const bool number = word.find_first_not_of("0123456789.+-%") == std::string_view::npos;
      if (!number && !named) {
        return out += " …";
      }
      named = false;
      out += ' ';
      out += word;
    }
    return out;
  }

  // The program a command line starts, without its folder, its arguments and the variables set before it.
  [[nodiscard]] inline std::string_view programName(std::string_view command) {
    while (!command.empty()) {
      command.remove_prefix(std::min(command.find_first_not_of(' '), command.size()));
      const std::string_view word = command.substr(0, command.find(' '));
      command.remove_prefix(word.size());
      if (word.find('=') == std::string_view::npos) {
        return word.substr(word.rfind('/') + 1);
      }
    }
    return {};
  }

  // Lets one copy of a line through per window, so a held key or a script that polls cannot push the rest of the trail
  // out of the log.
  class Repeats {
  public:
    using Clock = std::chrono::steady_clock;

    [[nodiscard]] bool pass(std::string_view line, Clock::duration window, Clock::time_point now = Clock::now()) {
      auto it = std::ranges::find(m_lines, line, &Line::text);
      if (it != m_lines.end()) {
        const bool due = now - it->at >= window;
        if (due) {
          it->at = now;
        }
        return due;
      }
      if (m_lines.size() == kMax) {
        m_lines.erase(std::ranges::min_element(m_lines, {}, &Line::at));
      }
      m_lines.push_back({std::string(line), now});
      return true;
    }

  private:
    static constexpr std::size_t kMax = 32;
    struct Line {
      std::string text;
      Clock::time_point at;
    };
    std::vector<Line> m_lines;
  };

  // A key held down repeats its action faster than this.
  inline constexpr std::chrono::milliseconds kHeldKey{300};

} // namespace andromeda::trail
