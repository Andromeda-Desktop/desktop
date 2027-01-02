#pragma once

#include <string>
#include <string_view>

// Finding a tool by what people call it: its name here, its name in Word, plain words for what it does, and the same in
// Nepali, whatever language the app speaks.
namespace viewer::tools {

  // The further words for a tool or a command; empty for one without.
  [[nodiscard]] std::string_view wordsFor(std::string_view id);

  // How well `query` fits: each word of it has to begin a word of the name or of the further words. 0 for no fit, more for
  // the name than for the rest, and most where the name begins with the query.
  [[nodiscard]] double fits(std::string_view query, std::string_view name, std::string_view words);

} // namespace viewer::tools
