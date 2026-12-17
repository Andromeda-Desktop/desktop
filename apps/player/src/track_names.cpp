#include "track_names.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <initializer_list>
#include <unordered_map>
#include <utility>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#else
#include <unicode/uchar.h>
#include <unicode/uloc.h>
#include <unicode/ustring.h>
#endif

namespace {
  // ISO 639-2/B codes (Matroska writes these) and their /T twins, the only three-letter form locale data knows.
  constexpr std::array<std::pair<std::string_view, std::string_view>, 20> kBibliographic{{
      {"alb", "sqi"}, {"arm", "hye"}, {"baq", "eus"}, {"bur", "mya"}, {"chi", "zho"}, {"cze", "ces"}, {"dut", "nld"},
      {"fre", "fra"}, {"geo", "kat"}, {"ger", "deu"}, {"gre", "ell"}, {"ice", "isl"}, {"mac", "mkd"}, {"mao", "mri"},
      {"may", "msa"}, {"per", "fas"}, {"rum", "ron"}, {"slo", "slk"}, {"tib", "bod"}, {"wel", "cym"},
  }};

  // "fre_CA" -> "fra-ca": a BCP 47 tag with a terminology language code.
  std::string bcp47(std::string_view tag) {
    std::string out(tag);
    std::ranges::replace(out, '_', '-');
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const std::string_view primary = std::string_view(out).substr(0, out.find('-'));
    if (const auto* it = std::ranges::find(kBibliographic, primary, &std::pair<std::string_view, std::string_view>::first);
        it != kBibliographic.end()) {
      out.replace(0, primary.size(), it->second);
    }
    return out;
  }

  bool sameLetters(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
  }

#if defined(__APPLE__)
  struct Ref {
    CFTypeRef ref = nullptr;
    ~Ref() {
      if (ref != nullptr) {
        CFRelease(ref);
      }
    }
  };

  CFStringRef cfString(std::string_view text) {
    return CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(text.data()),
                                   static_cast<CFIndex>(text.size()), kCFStringEncodingUTF8, false);
  }

  std::string utf8(CFStringRef text) {
    if (text == nullptr) {
      return {};
    }
    const CFIndex size = CFStringGetMaximumSizeForEncoding(CFStringGetLength(text), kCFStringEncodingUTF8) + 1;
    std::string out(static_cast<std::size_t>(size), '\0');
    if (!CFStringGetCString(text, out.data(), size, kCFStringEncodingUTF8)) {
      return {};
    }
    out.resize(std::char_traits<char>::length(out.c_str()));
    return out;
  }

  std::string capitalized(CFStringRef name, CFLocaleRef locale) {
    if (name == nullptr || CFStringGetLength(name) == 0) {
      return {};
    }
    const CFRange first = CFStringGetRangeOfComposedCharactersAtIndex(name, 0);
    Ref whole{CFStringCreateMutableCopy(nullptr, 0, name)};
    auto* mutableName = static_cast<CFMutableStringRef>(const_cast<void*>(whole.ref));
    Ref sub{CFStringCreateWithSubstring(nullptr, name, first)};
    Ref upper{CFStringCreateMutableCopy(nullptr, 0, static_cast<CFStringRef>(sub.ref))};
    CFStringUppercase(static_cast<CFMutableStringRef>(const_cast<void*>(upper.ref)), locale);
    CFStringReplace(mutableName, first, static_cast<CFStringRef>(upper.ref));
    return utf8(mutableName);
  }

  LanguageName lookup(const std::string& tag, const std::string& display) {
    Ref tagString{cfString(tag)};
    Ref id{CFLocaleCreateCanonicalLocaleIdentifierFromString(nullptr, static_cast<CFStringRef>(tagString.ref))};
    Ref parts{CFLocaleCreateComponentsFromLocaleIdentifier(nullptr, static_cast<CFStringRef>(id.ref))};
    const auto part = [&](CFStringRef key) {
      return parts.ref != nullptr ? static_cast<CFStringRef>(CFDictionaryGetValue(static_cast<CFDictionaryRef>(parts.ref), key))
                                  : nullptr;
    };
    const CFStringRef language = part(kCFLocaleLanguageCode);
    if (language == nullptr) {
      return {};
    }
    Ref displayString{display.empty() ? nullptr : cfString(display)};
    Ref locale{CFLocaleCreate(nullptr, display.empty() ? static_cast<CFStringRef>(id.ref)
                                                      : static_cast<CFStringRef>(displayString.ref))};
    const auto* where = static_cast<CFLocaleRef>(locale.ref);
    Ref name{CFLocaleCopyDisplayNameForPropertyValue(where, kCFLocaleLanguageCode, language)};
    if (name.ref == nullptr) {
      return {};
    }
    LanguageName out{.language = capitalized(static_cast<CFStringRef>(name.ref), where)};
    if (const CFStringRef region = part(kCFLocaleCountryCode); region != nullptr) {
      Ref regionName{CFLocaleCopyDisplayNameForPropertyValue(where, kCFLocaleCountryCode, region)};
      out.region = utf8(static_cast<CFStringRef>(regionName.ref));
    }
    return out;
  }
#else
  std::string utf8(const UChar* text, std::int32_t length) {
    std::array<char, 256> out{};
    std::int32_t size = 0;
    UErrorCode status = U_ZERO_ERROR;
    u_strToUTF8(out.data(), static_cast<std::int32_t>(out.size()), &size, text, length, &status);
    return U_SUCCESS(status) ? std::string(out.data(), static_cast<std::size_t>(size)) : std::string();
  }

  // ICU echoes a code it has no name for; a language without locale data of its own ("grc") still gets a real name
  // from the fallback locale, so U_USING_DEFAULT_WARNING alone does not mean "unknown".
  template <typename Display>
  std::string displayName(Display display, const char* id, const char* in, std::string_view code, bool capitalize) {
    std::array<UChar, 128> name{};
    UErrorCode status = U_ZERO_ERROR;
    const std::int32_t length = display(id, in, name.data(), static_cast<std::int32_t>(name.size()), &status);
    if (U_FAILURE(status) || length <= 0) {
      return {};
    }
    // CLDR capitalises a language name that opens a menu item ("français" -> "Français").
    if (capitalize && !U16_IS_SURROGATE(name[0])) {
      name[0] = static_cast<UChar>(u_totitle(name[0]));
    }
    std::string out = utf8(name.data(), length);
    return sameLetters(out, code) ? std::string() : out;
  }

  LanguageName lookup(const std::string& tag, const std::string& display) {
    std::array<char, ULOC_FULLNAME_CAPACITY> id{};
    UErrorCode status = U_ZERO_ERROR;
    uloc_forLanguageTag(tag.c_str(), id.data(), static_cast<std::int32_t>(id.size()), nullptr, &status);
    std::array<char, ULOC_LANG_CAPACITY> language{};
    UErrorCode langStatus = U_ZERO_ERROR;
    uloc_getLanguage(id.data(), language.data(), static_cast<std::int32_t>(language.size()), &langStatus);
    if (U_FAILURE(status) || U_FAILURE(langStatus) || language[0] == '\0') {
      return {};
    }
    const char* in = display.empty() ? id.data() : display.c_str();
    LanguageName out{.language = displayName(uloc_getDisplayLanguage, id.data(), in, language.data(), true)};
    std::array<char, ULOC_COUNTRY_CAPACITY> country{};
    UErrorCode countryStatus = U_ZERO_ERROR;
    uloc_getCountry(id.data(), country.data(), static_cast<std::int32_t>(country.size()), &countryStatus);
    if (!out.language.empty() && U_SUCCESS(countryStatus) && country[0] != '\0') {
      out.region = displayName(uloc_getDisplayCountry, id.data(), in, country.data(), false);
    }
    return out;
  }
#endif

  // Undetermined, several, none, uncoded and private-use (qaa-qtz) codes name no language a row could show.
  bool namesNoLanguage(std::string_view primary) {
    return primary == "und" || primary == "mul" || primary == "zxx" || primary == "mis" ||
           (primary.size() == 3 && primary >= "qaa" && primary <= "qtz");
  }

  // "English (SDH)" -> "SDH", "English" -> "": the part of a title that the language label does not already say.
  std::string withoutLanguage(std::string_view title, std::initializer_list<std::string_view> names) {
    constexpr std::array<std::string_view, 11> kJoins{" ", "-", "–", "—", ":", "(", "[", ",", "·", "/", "|"};
    constexpr std::array<std::string_view, 4> kEnds{" ", ")", "]", "."};
    for (const std::string_view name : names) {
      if (name.empty() || title.size() < name.size() || !sameLetters(title.substr(0, name.size()), name)) {
        continue;
      }
      std::string_view rest = title.substr(name.size());
      if (!rest.empty() && std::ranges::none_of(kJoins, [&](std::string_view j) { return rest.starts_with(j); })) {
        continue;
      }
      for (bool trimmed = true; trimmed;) {
        trimmed = false;
        for (const std::string_view j : kJoins) {
          if (j != "(" && j != "[" && rest.starts_with(j)) {
            rest.remove_prefix(j.size());
            trimmed = true;
          }
        }
      }
      const bool wrapped = rest.starts_with("(") || rest.starts_with("[");
      if (wrapped) {
        rest.remove_prefix(1);
      }
      for (bool trimmed = true; trimmed;) {
        trimmed = false;
        for (const std::string_view e : kEnds) {
          if (rest.ends_with(e) && (e == " " || e == "." || wrapped)) {
            rest.remove_suffix(e.size());
            trimmed = true;
          }
        }
      }
      return std::string(rest);
    }
    return std::string(title);
  }
} // namespace

LanguageName languageName(std::string_view tag, std::string_view display) {
  if (tag.empty()) {
    return {};
  }
  // A file repeats a handful of tags across its tracks; locale data never changes while the process runs.
  thread_local std::unordered_map<std::string, LanguageName> known;
  std::string key = std::string(tag) + '\n' + std::string(display);
  if (const auto it = known.find(key); it != known.end()) {
    return it->second;
  }
  const std::string id = bcp47(tag);
  LanguageName name;
  if (!namesNoLanguage(std::string_view(id).substr(0, id.find('-')))) {
    name = lookup(id, display.empty() ? std::string() : bcp47(display));
  }
  return known.emplace(std::move(key), std::move(name)).first->second;
}

TrackName nameTrack(const MpvPlayer::Track& track) {
  TrackName out;
  const bool subtitle = track.kind == MpvPlayer::TrackKind::Subtitle;
  const LanguageName own = languageName(track.language);
  std::string title;
  if (!own.language.empty()) {
    out.label = own.language;
    title = withoutLanguage(track.title,
                            {own.language, languageName(track.language, "en").language, track.language});
    if (track.external && title == track.file) {
      title.clear();
    }
  } else {
    out.label = !track.title.empty() ? track.title : track.file;
  }
  const bool fileShown = out.label == track.file;
  if (track.external && !track.file.empty() && !fileShown) {
    out.note = TrackName::Note::Text;
    out.text = track.file;
  } else if (subtitle && track.forced) {
    out.note = TrackName::Note::Forced;
  } else if (subtitle && track.hearingImpaired) {
    out.note = TrackName::Note::Sdh;
  } else if (!title.empty()) {
    out.note = TrackName::Note::Text;
    out.text = std::move(title);
  } else if (!own.region.empty()) {
    out.note = TrackName::Note::Text;
    out.text = own.region;
  } else if (!subtitle && track.channels > 0) {
    out.note = TrackName::Note::Channels;
    out.channels = track.channels;
  }
  return out;
}

std::vector<TrackName> nameTracks(std::span<const MpvPlayer::Track> tracks) {
  std::vector<TrackName> names;
  names.reserve(tracks.size());
  for (const MpvPlayer::Track& track : tracks) {
    names.push_back(nameTrack(track));
  }
  const auto readsSame = [](const TrackName& a, const TrackName& b) {
    return !a.label.empty() && a.label == b.label && a.note == b.note && a.text == b.text && a.channels == b.channels;
  };
  for (std::size_t i = 0; i < names.size(); ++i) {
    for (std::size_t j = i + 1; j < names.size(); ++j) {
      if (readsSame(names[i], names[j])) {
        names[i].number = tracks[i].id;
        names[j].number = tracks[j].id;
      }
    }
  }
  return names;
}
