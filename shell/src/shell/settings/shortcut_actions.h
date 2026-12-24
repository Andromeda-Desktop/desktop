#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

// The actions a shortcut can run and their names, for Settings > Shortcuts and the launcher's commands.
namespace settings {

  // "spawn:foot" is the action "spawn" with the argument "foot".
  [[nodiscard]] std::string_view actionName(std::string_view action);
  [[nodiscard]] std::string_view actionArgument(std::string_view action);
  [[nodiscard]] std::string firstWord(std::string_view text);
  [[nodiscard]] std::string humanize(std::string_view verb);
  [[nodiscard]] std::optional<std::string> shellCommand(std::string_view action);
  [[nodiscard]] std::string shellTitle(std::string_view command);
  [[nodiscard]] std::string_view shellCategory(std::string_view command, std::string_view chord);
  [[nodiscard]] std::string_view actionCategory(std::string_view name);
  // The shell commands offered without typing one, as "andromeda-shell msg" takes them.
  [[nodiscard]] std::span<const std::string_view> shellActions();

} // namespace settings
