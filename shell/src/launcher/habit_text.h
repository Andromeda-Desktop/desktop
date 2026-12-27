#pragma once

#include <string>
#include <string_view>

// Formatting rules for the names and keys a user gives to launcher results.
namespace launcher {

  // A compositor chord as rows show it: "SUPER+SHIFT+S" is "Super Shift S".
  [[nodiscard]] std::string chordText(std::string_view chord);

  // Snippet name safe for a file name (no outer blanks, slash, control bytes or leading dot; at most 80 bytes).
  [[nodiscard]] std::string snippetName(std::string_view typed);

} // namespace launcher
