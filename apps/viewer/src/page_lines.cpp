#include "page_lines.h"

#include "calendar/bikram_sambat.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <ctime>
#include <format>
#include <utility>

namespace viewer {

  namespace {
    struct Pattern {
      const char* before; // "page" stands for the word for a page
      const char* text;
      char32_t zero;
    };
    constexpr std::array<Pattern, kNumberPatterns> kPatterns{Pattern{"", "{n}", U'0'}, Pattern{"", "{n} / {all}", U'0'}, Pattern{"page", "{n}", U'0'},
                                                             Pattern{"", "{n}", U'०'}, Pattern{"", "{n} / {all}", U'०'}, Pattern{"पृष्ठ", "{n}", U'०'}};
    constexpr std::array<const char*, 12> kMonths{"January", "February", "March",     "April",   "May",      "June",
                                                  "July",    "August",   "September", "October", "November", "December"};
    constexpr std::array<const char*, 12> kNepaliMonths{"वैशाख", "जेठ", "असार", "साउन", "भदौ", "असोज", "कात्तिक", "मंसिर", "पुस", "माघ", "फागुन", "चैत"};
    constexpr std::size_t kLongest = 200;       // bytes of the words
    constexpr std::size_t kLongestBefore = 60;  // of what stands before a number
    constexpr std::size_t kMostDigits = 9;
    constexpr std::string_view kNepaliDigit = "\xe0\xa5"; // then 0xa6 to 0xaf

    std::string utf8(char32_t c) {
      if (c < 0x80) {
        return {static_cast<char>(c)};
      }
      return {static_cast<char>(0xE0 | (c >> 12U)), static_cast<char>(0x80 | ((c >> 6U) & 0x3FU)), static_cast<char>(0x80 | (c & 0x3FU))};
    }

    std::string digits(std::string_view latin, char32_t zero) {
      std::string out;
      for (const char c : latin) {
        out += c >= '0' && c <= '9' ? utf8(zero + static_cast<char32_t>(c - '0')) : std::string(1, c);
      }
      return out;
    }

    // The words before the pattern's own, and with a space after them, or nothing.
    std::string wordOf(const Pattern& p, std::string_view page) {
      const std::string_view before = p.before;
      return before.empty() ? std::string() : std::string(before == "page" ? page : before) + " ";
    }

    // Cut to this many bytes, but not inside a letter.
    std::string cut(std::string_view text, std::size_t most) {
      if (text.size() > most) {
        while (most > 0 && (static_cast<unsigned char>(text[most]) & 0xC0U) == 0x80U) {
          --most;
        }
        text = text.substr(0, most);
      }
      return std::string(text);
    }

    template <typename T> void put(std::vector<std::uint8_t>& out, T value) {
      static_assert(sizeof(T) == 4);
      const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
      out.insert(out.end(), bytes, bytes + 4);
    }

    template <typename T> T take(std::span<const std::uint8_t>& from) {
      static_assert(sizeof(T) == 4);
      T value{};
      if (from.size() < 4) {
        from = {};
        return value;
      }
      std::memcpy(&value, from.data(), 4);
      from = from.subspan(4);
      return value;
    }

    // As the helper gets it: with {n} and {all} where the numbers go.
    std::string wire(const PageLine& line, std::string_view name, std::string_view page) {
      switch (line.kind) {
      case LineKind::Number: {
        const Pattern& p = kPatterns[std::min(line.how, kPatterns.size() - 1)];
        return wordOf(p, page) + line.text + p.text;
      }
      case LineKind::Name: return std::string(name);
      case LineKind::Date:
      case LineKind::Words: return line.text;
      }
      return {};
    }
  } // namespace

  std::string numberExample(std::size_t pattern, long n, long all, std::string_view page) {
    PageNumbers plain;
    plain.lines.front().how = pattern;
    return said(plain.lines.front(), plain, n, all, {}, page);
  }

  bool numberIsNepali(std::size_t pattern) { return pattern < kPatterns.size() && kPatterns[pattern].zero == U'०'; }

  std::string dateText(std::size_t pattern, std::chrono::year_month_day day) {
    if (pattern >= 2) {
      if (const auto nepali = bikram_sambat::fromGregorian(std::chrono::sys_days{day})) {
        const std::string text = pattern == 2 ? std::format("{} {} {}", nepali->day, kNepaliMonths[static_cast<std::size_t>(nepali->month)], nepali->year)
                                              : std::format("{}/{:02}/{:02}", nepali->year, nepali->month + 1, nepali->day);
        return digits(text, U'०');
      }
      pattern -= 2; // past the years whose months are known
    }
    const auto month = static_cast<unsigned>(day.month());
    return pattern == 0 ? std::format("{} {} {}", static_cast<unsigned>(day.day()), kMonths[(month - 1) % 12], static_cast<int>(day.year()))
                        : std::format("{:04}-{:02}-{:02}", static_cast<int>(day.year()), month, static_cast<unsigned>(day.day()));
  }

  std::chrono::year_month_day today() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    return std::chrono::year{local.tm_year + 1900} / std::chrono::month{static_cast<unsigned>(local.tm_mon) + 1} / std::chrono::day{static_cast<unsigned>(local.tm_mday)};
  }

  std::string said(const PageLine& line, const PageNumbers& of, long n, long all, std::string_view name, std::string_view page) {
    std::string text = wire(line, name, page);
    if (line.kind != LineKind::Number) {
      return text;
    }
    const char32_t zero = kPatterns[std::min(line.how, kPatterns.size() - 1)].zero;
    // From the end: the number is after what was typed before it.
    for (const auto& [key, value] : {std::pair<std::string_view, long>{"{all}", all}, {"{n}", n}}) {
      if (const auto at = text.rfind(key); at != std::string::npos) {
        text.replace(at, key.size(), digits(std::format("{:0{}}", value, of.least), zero));
      }
    }
    return text;
  }

  PageLine* numberOf(PageNumbers& numbers) {
    const auto at = std::ranges::find(numbers.lines, LineKind::Number, &PageLine::kind);
    return at == numbers.lines.end() ? nullptr : &*at;
  }

  std::string startText(const PageNumbers& numbers) {
    const auto at = std::ranges::find(numbers.lines, LineKind::Number, &PageLine::kind);
    return (at == numbers.lines.end() ? std::string() : at->text) + std::format("{:0{}}", numbers.first, numbers.least);
  }

  void setStart(PageNumbers& numbers, std::string_view typed) {
    // Digits of either kind; how they are written is the pattern's to say.
    std::string latin;
    for (std::size_t i = 0; i < typed.size(); ++i) {
      const auto last = i + 2 < typed.size() ? static_cast<unsigned char>(typed[i + 2]) : 0U;
      if (typed.substr(i, 2) == kNepaliDigit && last >= 0xA6U && last <= 0xAFU) {
        latin += static_cast<char>('0' + (last - 0xA6U));
        i += 2;
      } else {
        latin += typed[i];
      }
    }
    std::size_t from = latin.size();
    while (from > 0 && latin.size() - from < kMostDigits && latin[from - 1] >= '0' && latin[from - 1] <= '9') {
      --from;
    }
    const std::string number = latin.substr(from);
    numbers.first = number.empty() ? 1 : std::stoi(number);
    // Zeros in front say how long the numbers are; without them each is as long as it needs to be.
    numbers.least = number.size() > 1 && number.front() == '0' ? static_cast<unsigned>(number.size()) : 1U;
    if (PageLine* line = numberOf(numbers)) {
      std::string before = latin.substr(0, from);
      std::erase_if(before, [](char c) { return c == '{' || c == '}' || static_cast<unsigned char>(c) < 0x20; });
      line->text = cut(before, kLongestBefore);
    }
  }

  std::vector<std::uint8_t> bytesOf(const PageNumbers& numbers, std::string_view name, std::string_view page) {
    const auto number = std::ranges::find(numbers.lines, LineKind::Number, &PageLine::kind);
    std::vector<std::uint8_t> out;
    put(out, numbers.size);
    put(out, static_cast<std::int32_t>(numbers.first));
    put(out, static_cast<std::uint32_t>(number == numbers.lines.end() ? U'0' : kPatterns[std::min(number->how, kPatterns.size() - 1)].zero));
    put(out, std::uint32_t{numbers.least});
    put(out, std::uint32_t{numbers.sheets ? 1U : 0U});
    const std::size_t count = out.size();
    put(out, std::uint32_t{0});
    std::uint32_t lines = 0;
    for (const PageLine& line : numbers.lines) {
      const std::string text = cut(wire(line, name, page), kLongest);
      if (text.find_first_not_of(' ') == std::string::npos || lines == kPlaces) {
        continue;
      }
      put(out, line.place);
      put(out, static_cast<std::uint32_t>(line.kind));
      put(out, static_cast<std::uint32_t>(line.how));
      put(out, static_cast<std::uint32_t>(text.size()));
      out.insert(out.end(), text.begin(), text.end());
      ++lines;
    }
    std::memcpy(out.data() + count, &lines, 4);
    return out;
  }

  PageNumbers numbersFrom(std::span<const std::uint8_t> bytes, std::string_view page) {
    PageNumbers out;
    out.lines.clear();
    out.size = take<float>(bytes);
    out.first = std::max(0, take<std::int32_t>(bytes));
    (void)take<std::uint32_t>(bytes); // the zero, which the pattern has
    out.least = std::clamp(take<std::uint32_t>(bytes), 1U, static_cast<unsigned>(kMostDigits));
    out.sheets = take<std::uint32_t>(bytes) == 1;
    out.size = out.size >= 4.0F && out.size <= 72.0F ? out.size : 10.0F;
    const auto count = std::min<std::size_t>(take<std::uint32_t>(bytes), kPlaces);
    for (std::size_t i = 0; i < count && !bytes.empty(); ++i) {
      PageLine line;
      line.place = std::min(take<std::uint32_t>(bytes), static_cast<std::uint32_t>(kPlaces - 1));
      line.kind = static_cast<LineKind>(std::min(take<std::uint32_t>(bytes), 3U));
      line.how = take<std::uint32_t>(bytes);
      const std::size_t told = take<std::uint32_t>(bytes);
      const std::size_t size = std::min(told, bytes.size());
      const std::string text(reinterpret_cast<const char*>(bytes.data()), size);
      bytes = bytes.subspan(size);
      if (line.kind == LineKind::Number) {
        line.how = line.how < kPatterns.size() ? line.how : 0;
        const Pattern& p = kPatterns[line.how];
        const std::string before = wordOf(p, page);
        const std::size_t end = text.rfind(p.text);
        if (end != std::string::npos && end >= before.size() && text.starts_with(before)) {
          line.text = text.substr(before.size(), end - before.size());
        }
      } else if (line.kind != LineKind::Name) {
        line.how = line.how < kDatePatterns ? line.how : 0;
        line.text = text;
      }
      out.lines.push_back(std::move(line));
    }
    return out;
  }

} // namespace viewer
