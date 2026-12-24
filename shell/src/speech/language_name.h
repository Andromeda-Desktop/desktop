#pragma once

#include "i18n/i18n_service.h"

#include <algorithm>
#include <string>
#include <string_view>

// A language a speech model hears, by its own name. An empty code is the user's; an unknown one shows as it is.
inline std::string speechLanguageName(std::string_view code) {
  const std::string_view wanted = code.empty() ? i18n::Service::instance().language() : code;
  const auto found = std::ranges::find(i18n::kSupportedLanguages, wanted, &i18n::LanguageOption::code);
  return std::string(found != i18n::kSupportedLanguages.end() ? found->displayName : wanted);
}
