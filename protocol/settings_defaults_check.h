#pragma once

// For an app's settings test: the installed defaults file (data/settings-defaults.toml) is the app's default settings.

#define TOML_HEADER_ONLY 1
#define TOML_EXCEPTIONS 0
#include "protocols/toml.h"

#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <variant>

namespace settings_defaults {

  // Empty when `file` holds what the app writes for default settings (`written`) and `parse` reads it as the defaults.
  template <typename Settings, typename Error>
  std::string problems(const std::string& file, std::string_view written,
                       std::variant<Settings, Error> (*parse)(std::string_view)) {
    std::ifstream in(file);
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    const toml::parse_result checked = toml::parse(text);
    const toml::parse_result expected = toml::parse(written);
    const std::variant<Settings, Error> loaded = parse(text);
    const Settings* settings = std::get_if<Settings>(&loaded);
    if (in && checked && expected && checked.table() == expected.table() && settings != nullptr
        && *settings == Settings{}) {
      return {};
    }
    return file + " does not hold the default settings; it must read:\n" + std::string(written);
  }

} // namespace settings_defaults
