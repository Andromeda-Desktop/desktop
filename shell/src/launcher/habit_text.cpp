#include "launcher/habit_text.h"

#include "util/string_utils.h"

#include <algorithm>

namespace {

  constexpr std::size_t kMaxName = 80;

} // namespace

std::string launcher::chordText(std::string_view chord) {
  std::string key(chord);
  std::ranges::replace(key, '+', ' ');
  if (key.starts_with("Mod ")) {
    key.replace(0, 3, "Super");
  }
  return key;
}

std::string launcher::snippetName(std::string_view typed) {
  std::string name = StringUtils::trim(typed);
  const bool usable = !name.empty() && name.size() <= kMaxName && !name.starts_with('.')
      && std::ranges::none_of(name, [](unsigned char c) { return c < 0x20 || c == 0x7F || c == '/'; });
  return usable ? name : std::string();
}
