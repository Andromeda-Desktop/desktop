#pragma once

#include "i18n/i18n_service.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

// What a speech model can hear and the UI list does not name, each by its own name.
inline constexpr std::array<i18n::LanguageOption, 25> kSpeechOnlyLanguages = {{
    {"bg", "Български"},
    {"bn", "বাংলা"},
    {"da", "Dansk"},
    {"el", "Ελληνικά"},
    {"et", "Eesti"},
    {"fa", "فارسی"},
    {"fi", "Suomi"},
    {"hi", "हिन्दी"},
    {"hr", "Hrvatski"},
    {"id", "Bahasa Indonesia"},
    {"lt", "Lietuvių"},
    {"lv", "Latviešu"},
    {"ms", "Bahasa Melayu"},
    {"mt", "Malti"},
    {"nb", "Norsk bokmål"},
    {"no", "Norsk"},
    {"pt", "Português"},
    {"sk", "Slovenčina"},
    {"sl", "Slovenščina"},
    {"sr", "Српски"},
    {"ta", "தமிழ்"},
    {"te", "తెలుగు"},
    {"th", "ไทย"},
    {"ur", "اردو"},
    {"zh", "中文"},
}};

// A language a speech model hears, by its own name. An empty code is the user's; an unknown one shows as it is.
inline std::string speechLanguageName(std::string_view code) {
  const std::string_view wanted = code.empty() ? i18n::Service::instance().language() : code;
  if (const auto own = std::ranges::find(i18n::kSupportedLanguages, wanted, &i18n::LanguageOption::code);
      own != i18n::kSupportedLanguages.end()) {
    return std::string(own->displayName);
  }
  if (const auto own = std::ranges::find(kSpeechOnlyLanguages, wanted, &i18n::LanguageOption::code);
      own != kSpeechOnlyLanguages.end()) {
    return std::string(own->displayName);
  }
  // "uk" is named by "uk-UA".
  const auto region = std::ranges::find_if(i18n::kSupportedLanguages, [wanted](const i18n::LanguageOption& option) {
    return !wanted.empty() && option.code.size() > wanted.size() && option.code.starts_with(wanted)
        && option.code[wanted.size()] == '-';
  });
  return std::string(region != i18n::kSupportedLanguages.end() ? region->displayName : wanted);
}
