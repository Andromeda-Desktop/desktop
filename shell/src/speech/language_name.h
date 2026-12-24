#pragma once

#include "i18n/i18n_service.h"

#include <algorithm>
#include <string>
#include <string_view>

// A language a speech model hears, by its own name. An empty code is the user's; an unknown one shows as it is.
inline std::string speechLanguageName(std::string_view code) {
  const std::string_view wanted = code.empty() ? i18n::Service::instance().language() : code;
  auto found = std::ranges::find(i18n::kSupportedLanguages, wanted, &i18n::LanguageOption::code);
  // "uk" is named by "uk-UA".
  if (found == i18n::kSupportedLanguages.end() && !wanted.empty()) {
    found = std::ranges::find_if(i18n::kSupportedLanguages, [wanted](const i18n::LanguageOption& option) {
      return option.code.size() > wanted.size() && option.code.starts_with(wanted) && option.code[wanted.size()] == '-';
    });
  }
  return std::string(found != i18n::kSupportedLanguages.end() ? found->displayName : wanted);
}
