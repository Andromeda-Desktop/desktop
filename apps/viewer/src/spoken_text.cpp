#include "spoken_text.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace viewer::spoken {

  namespace {
    // One letter from `at` on, which goes behind it.
    char32_t next(std::string_view text, std::size_t& at) {
      const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
      const unsigned char first = byte(at++);
      int more = first >= 0xF0U ? 3 : first >= 0xE0U ? 2 : first >= 0xC0U ? 1 : 0;
      char32_t c = more == 3 ? first & 0x07U : more == 2 ? first & 0x0FU : more == 1 ? first & 0x1FU : first;
      for (; more > 0 && at < text.size() && (byte(at) & 0xC0U) == 0x80U; --more) {
        c = (c << 6U) | (byte(at++) & 0x3FU);
      }
      return c;
    }

    bool inside(char32_t c, char32_t first, char32_t last) { return c >= first && c <= last; }

    bool digit(char32_t c) { return inside(c, '0', '9') || inside(c, 0x966, 0x96F); }

    // Small enough to say whether a word begins with a capital.
    bool capital(char32_t c) {
      return inside(c, 'A', 'Z') || (inside(c, 0xC0, 0xDE) && c != 0xD7) || inside(c, 0x391, 0x3A9) || inside(c, 0x400, 0x42F);
    }
    bool letter(char32_t c) {
      return inside(c, 'a', 'z') || capital(c) || (c >= 0xDF && !inside(c, 0x2000, 0x2BFF) && !inside(c, 0x3000, 0x3004) && c != 0xF7
          && !inside(c, 0x964, 0x96F) && !inside(c, 0xFF00, 0xFF0F));
    }

    bool space(char c) { return c == ' ' || c == '\n' || c == '\t'; }

    // The bytes a sentence ends with here, 0 when it does not.
    std::size_t endsHere(std::string_view text, std::size_t at) {
      for (const std::string_view mark : {"।", "॥", "。", "！", "？", "؟", "۔"}) {
        if (text.substr(at).starts_with(mark)) {
          return mark.size();
        }
      }
      if (text[at] == '\n') {
        return 1;
      }
      if (text[at] != '.' && text[at] != '!' && text[at] != '?') {
        return 0;
      }
      std::size_t end = at + 1;
      while (end < text.size() && (text[end] == '"' || text[end] == ')' || text[end] == '\'')) {
        ++end;
      }
      return end < text.size() && space(text[end]) ? end - at : 0;
    }

    float gap(float at, float from, float to) { return at < from ? from - at : at > to ? at - to : 0.0F; }
  } // namespace

  std::optional<Texts> read(std::span<const std::uint8_t> bytes, std::size_t count, std::size_t page) {
    std::size_t at = 0;
    const auto take = [&](void* to, std::size_t size) {
      if (size > bytes.size() - at) {
        return false;
      }
      std::memcpy(to, bytes.data() + at, size);
      at += size;
      return true;
    };
    Texts out;
    for (std::size_t i = 0; i < count; ++i) {
      std::array<std::uint32_t, 3> head{};
      if (!take(head.data(), sizeof(head)) || head[0] > 2 || head[1] > bytes.size() - at) {
        return std::nullopt;
      }
      Text one{.after = static_cast<After>(head[0]), .text = std::string(reinterpret_cast<const char*>(bytes.data()) + at, head[1])};
      at += head[1];
      std::size_t last = 0;
      for (std::uint32_t w = 0; w < head[2]; ++w) {
        std::array<std::uint32_t, 2> range{};
        std::array<float, 4> area{};
        if (!take(range.data(), sizeof(range)) || !take(area.data(), sizeof(area)) || range[0] < last || range[1] <= range[0]
            || range[1] > one.text.size() || !std::ranges::all_of(area, [](float v) { return std::isfinite(v); })) {
          return std::nullopt;
        }
        last = range[0];
        one.words.push_back({.start = range[0], .end = range[1], .page = page, .area = {area[0], area[1], area[2], area[3]}});
      }
      // One that is too long to be spoken in one go is cut behind a word.
      while (one.text.size() > kLongest) {
        std::size_t cut = one.text.rfind(' ', kLongest);
        if (cut == std::string::npos || cut == 0) {
          cut = kLongest;
          while ((static_cast<unsigned char>(one.text[cut]) & 0xC0U) == 0x80U) {
            --cut;
          }
        }
        Text rest{.after = After::Same, .text = one.text.substr(cut)};
        one.text.resize(cut);
        const auto behind = std::ranges::find_if(one.words, [&](const Word& word) { return word.end > cut; });
        for (auto it = behind; it != one.words.end(); ++it) {
          Word word = *it;
          word.start = word.start > cut ? word.start - cut : 0;
          word.end -= cut;
          rest.words.push_back(word);
        }
        one.words.erase(behind, one.words.end());
        out.push_back(std::exchange(one, std::move(rest)));
      }
      out.push_back(std::move(one));
    }
    return out;
  }

  std::string language(std::string_view text) {
    struct Script {
      const char* tag;
      char32_t first;
      char32_t last;
      std::size_t count = 0;
    };
    std::array<Script, 20> scripts{{{"ja", 0x3040, 0x30FF}, {"en", 'A', 0x24F}, {"el", 0x370, 0x3FF}, {"ru", 0x400, 0x52F}, {"he", 0x590, 0x5FF},
                                    {"ar", 0x600, 0x6FF}, {"ne", 0x900, 0x97F}, {"bn", 0x980, 0x9FF}, {"pa", 0xA00, 0xA7F}, {"gu", 0xA80, 0xAFF},
                                    {"or", 0xB00, 0xB7F}, {"ta", 0xB80, 0xBFF}, {"te", 0xC00, 0xC7F}, {"kn", 0xC80, 0xCFF}, {"ml", 0xD00, 0xD7F},
                                    {"si", 0xD80, 0xDFF}, {"th", 0xE00, 0xE7F}, {"my", 0x1000, 0x109F}, {"zh", 0x4E00, 0x9FFF}, {"ko", 0xAC00, 0xD7AF}}};
    for (std::size_t at = 0; at < text.size();) {
      const char32_t c = next(text, at);
      if (!letter(c)) {
        continue;
      }
      for (Script& script : scripts) {
        script.count += inside(c, script.first, script.last) ? 1U : 0U;
      }
    }
    const auto most = std::ranges::max_element(scripts, {}, &Script::count);
    if (most->count == 0) {
      return {};
    }
    const std::string_view tag = most->tag;
    if (tag == "zh" && scripts[0].count > 0) {
      return "ja"; // it writes with both
    }
    if (tag != "ne") {
      return std::string(tag);
    }
    // Nepali and Hindi share their letters: their smallest words tell them apart.
    const auto words = [&](std::initializer_list<std::string_view> all) {
      std::size_t found = 0;
      for (const std::string_view word : all) {
        for (std::size_t at = text.find(word); at != std::string_view::npos; at = text.find(word, at + word.size())) {
          const std::size_t end = at + word.size();
          const bool begins = at == 0 || static_cast<unsigned char>(text[at - 1]) < 0x80U;
          const bool ends = end == text.size() || static_cast<unsigned char>(text[end]) < 0x80U || text.substr(end).starts_with("।");
          found += begins && ends ? 1U : 0U;
        }
      }
      return found;
    };
    const std::size_t hindi = words({"है", "हैं", "के", "का", "की", "में", "और", "से", "को", "यह", "नहीं", "था", "थी", "गया"});
    std::size_t nepali = words({"छ", "छन्", "र", "हो", "भएको", "गर्ने", "गरेको", "पनि", "यो", "थियो", "छैन", "गर्नु", "लागि", "तथा"});
    for (const std::string_view ending : {"को ", "हरू", "मा ", "ले ", "लाई "}) { // written on to the word before
      for (std::size_t at = text.find(ending); at != std::string_view::npos; at = text.find(ending, at + ending.size())) {
        nepali += at > 0 && static_cast<unsigned char>(text[at - 1]) >= 0x80U ? 1U : 0U;
      }
    }
    return hindi > nepali ? "hi" : "ne";
  }

  bool goesOn(std::string_view one, std::string_view after) {
    while (!one.empty() && space(one.back())) {
      one.remove_suffix(1);
    }
    std::size_t at = one.size();
    while (at > 0 && (static_cast<unsigned char>(one[--at]) & 0xC0U) == 0x80U) {
    }
    if (one.empty()) {
      return false;
    }
    const char32_t last = next(one, at);
    if (!letter(last) && !digit(last) && last != ',' && last != ';' && last != '-' && last != '(') {
      return false;
    }
    for (at = 0; at < after.size();) {
      const char32_t c = next(after, at);
      if (digit(c)) {
        return false;
      }
      if (letter(c)) {
        return !capital(c);
      }
    }
    return false;
  }

  std::size_t sentenceStart(std::string_view text, std::size_t at) {
    std::size_t start = 0;
    at = std::min(at, text.size());
    for (std::size_t i = 0; i < at; ++i) {
      const std::size_t end = endsHere(text, i);
      if (end == 0) {
        continue;
      }
      std::size_t begins = i + end;
      while (begins < text.size() && space(text[begins])) {
        ++begins;
      }
      if (begins > at || begins == text.size()) {
        break;
      }
      start = begins;
      i = std::max(i, begins - 1);
    }
    return start;
  }

  void Piece::add(const Text& more, bool join) {
    if (!text.empty()) {
      const After after = join ? After::Same : more.after;
      text += after == After::Break ? "\n\n" : after == After::Cell ? ", " : " ";
    }
    const std::size_t from = text.size();
    text += more.text;
    for (Word word : more.words) {
      word.start += from;
      word.end += from;
      words.push_back(word);
    }
  }

  std::span<const Word> Piece::between(std::size_t start, std::size_t end) const {
    const auto first = std::ranges::find_if(words, [&](const Word& word) { return word.end > start; });
    const auto last = std::find_if(first, words.end(), [&](const Word& word) { return word.start >= end; });
    return {first, last};
  }

  std::vector<Line> lines(std::span<const Word> words) {
    std::vector<Line> out;
    for (const Word& word : words) {
      const RectF& a = word.area;
      if (!out.empty() && out.back().page == word.page) {
        RectF& b = out.back().area;
        const float height = std::max(a.y1 - a.y0, b.y1 - b.y0);
        const float shared = std::min(a.y1, b.y1) - std::max(a.y0, b.y0);
        if (shared > 0.5F * std::min(a.y1 - a.y0, b.y1 - b.y0) && gap(a.x0, b.x0, b.x1) < 2.0F * height) {
          b = {std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)};
          continue;
        }
      }
      out.push_back({.page = word.page, .area = a});
    }
    return out;
  }

  std::optional<Place> nearest(const Texts& texts, float x, float y) {
    std::optional<Place> found;
    float least = std::numeric_limits<float>::max();
    for (std::size_t i = 0; i < texts.size(); ++i) {
      for (const Word& word : texts[i].words) {
        // A word on the same line is meant sooner than one above or below.
        const float off = gap(x, word.area.x0, word.area.x1) + 4.0F * gap(y, word.area.y0, word.area.y1);
        if (off < least) {
          least = off;
          found = Place{.text = i, .at = word.start};
        }
      }
    }
    return found;
  }

  std::optional<Place> below(const Texts& texts, float y) {
    for (std::size_t i = 0; i < texts.size(); ++i) {
      for (const Word& word : texts[i].words) {
        if ((word.area.y0 + word.area.y1) / 2.0F >= y) {
          return Place{.text = i, .at = word.start};
        }
      }
    }
    return std::nullopt;
  }

} // namespace viewer::spoken
