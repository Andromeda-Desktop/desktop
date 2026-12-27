#include "flowing_text.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace viewer::flowing {

  namespace {
    bool space(char c) { return c == ' ' || c == '\t' || c == '\n'; }

    bool begins(std::string_view text, std::size_t at) { return at >= text.size() || (static_cast<unsigned char>(text[at]) & 0xC0U) != 0x80U; }

    char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
  } // namespace

  std::optional<Blocks> read(std::span<const std::uint8_t> bytes, std::size_t count, std::size_t page) {
    std::size_t at = 0;
    const auto take = [&](void* to, std::size_t size) {
      if (size > bytes.size() - at) {
        return false;
      }
      std::memcpy(to, bytes.data() + at, size);
      at += size;
      return true;
    };
    const auto area = [&](RectF& to) {
      std::array<float, 4> v{};
      if (!take(v.data(), sizeof(v)) || !std::ranges::all_of(v, [](float side) { return std::isfinite(side); })) {
        return false;
      }
      to = {v[0], v[1], v[2], v[3]};
      return true;
    };
    Blocks out;
    for (std::size_t i = 0; i < count; ++i) {
      std::array<std::uint32_t, 2> look{};
      std::array<std::uint32_t, 3> sizes{};
      Block one{.page = page};
      if (!take(look.data(), sizeof(look)) || look[0] == 4 || look[0] > 8 || look[1] > 3 || !area(one.area) || !take(sizes.data(), sizeof(sizes))
          || sizes[0] > bytes.size() - at) {
        return std::nullopt;
      }
      one.kind = look[0] > 4 ? Kind::Heading : static_cast<Kind>(look[0]);
      one.level = look[0] > 4 ? static_cast<int>(look[0]) - 4 : 0;
      one.align = static_cast<Align>(look[1]);
      one.text.assign(reinterpret_cast<const char*>(bytes.data()) + at, sizes[0]);
      at += sizes[0];
      const auto range = [&](std::uint32_t start, std::uint32_t end) {
        return start < end && end <= one.text.size() && begins(one.text, start) && begins(one.text, end);
      };
      for (std::uint32_t w = 0; w < sizes[1]; ++w) {
        std::array<std::uint32_t, 2> place{};
        spoken::Word word{.page = page};
        if (!take(place.data(), sizeof(place)) || !area(word.area) || !range(place[0], place[1])
            || (!one.words.empty() && place[0] < one.words.back().start)) {
          return std::nullopt;
        }
        word.start = place[0];
        word.end = place[1];
        one.words.push_back(word);
      }
      for (std::uint32_t s = 0; s < sizes[2]; ++s) {
        std::array<std::uint32_t, 3> span{};
        if (!take(span.data(), sizeof(span)) || !range(span[0], span[1]) || (!one.spans.empty() && span[0] < one.spans.back().end)) {
          return std::nullopt;
        }
        one.spans.push_back({.start = span[0], .end = span[1], .bold = (span[2] & 1U) != 0, .italic = (span[2] & 2U) != 0});
      }
      out.push_back(std::move(one));
    }
    return out;
  }

  bool join(Blocks& one, Blocks& next) {
    const auto last = std::find_if(one.rbegin(), one.rend(), [](const Block& block) { return block.kind != Kind::Note; });
    if (last == one.rend() || next.empty() || next.front().kind != Kind::Text || (last->kind != Kind::Text && last->kind != Kind::Item)
        || last->text.size() < 40 || !spoken::goesOn(last->text, next.front().text)) {
      return false;
    }
    Block& more = next.front();
    last->text += ' ';
    const std::size_t from = last->text.size();
    last->text += more.text;
    for (spoken::Word word : more.words) {
      word.start += from;
      word.end += from;
      last->words.push_back(word);
    }
    for (Span span : more.spans) {
      span.start += from;
      span.end += from;
      last->spans.push_back(span);
    }
    next.erase(next.begin());
    return true;
  }

  std::size_t signOf(const Block& block) {
    if (block.kind != Kind::Item) {
      return 0;
    }
    const std::size_t end = block.text.find(' ');
    return end == std::string::npos || end > 16 ? 0 : end + 1;
  }

  bool rightToLeft(std::string_view text) {
    for (std::size_t i = 0; i + 1 < text.size(); ++i) {
      const auto c = static_cast<unsigned char>(text[i]);
      if (c >= 0xD6 && c <= 0xDF) { // Hebrew, Arabic, Syriac, Thaana, N'Ko
        return true;
      }
      if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0xC3 && c < 0xD6) || c >= 0xE0) {
        return c == 0xEF && static_cast<unsigned char>(text[i + 1]) >= 0xAD && static_cast<unsigned char>(text[i + 1]) <= 0xBB; // their joined forms
      }
    }
    return false;
  }

  std::optional<std::pair<std::size_t, std::size_t>> touched(const Block& block, std::size_t page, const RectF& area, std::string_view what) {
    std::optional<std::pair<std::size_t, std::size_t>> out;
    for (const spoken::Word& word : block.words) {
      const RectF& a = word.area;
      const float w = std::min(a.x1, area.x1) - std::max(a.x0, area.x0);
      const float h = std::min(a.y1, area.y1) - std::max(a.y0, area.y0);
      const float wide = std::min(a.x1 - a.x0, area.x1 - area.x0);
      const float high = std::min(a.y1 - a.y0, area.y1 - area.y0);
      if (word.page == page && w > 0.0F && h > 0.0F && w >= 0.2F * wide && h >= 0.5F * high) {
        out = out ? std::pair{std::min(out->first, word.start), std::max(out->second, word.end)} : std::pair{word.start, word.end};
      }
    }
    if (out && !what.empty()) {
      const std::string_view held = std::string_view(block.text).substr(out->first, out->second - out->first);
      const auto found = std::ranges::search(held, what, [](char a, char b) { return lower(a) == lower(b); });
      if (!found.empty()) {
        const auto start = out->first + static_cast<std::size_t>(found.begin() - held.begin());
        return std::pair{start, start + what.size()};
      }
    }
    return out;
  }

  std::pair<std::size_t, std::size_t> wordAt(std::string_view text, std::size_t at) {
    at = std::min(at, text.size());
    std::size_t start = at;
    std::size_t end = at;
    while (start > 0 && !space(text[start - 1])) {
      --start;
    }
    while (end < text.size() && !space(text[end])) {
      ++end;
    }
    constexpr std::string_view kAround = ".,;:!?()[]\"'";
    while (end > start && kAround.contains(text[end - 1])) {
      --end;
    }
    while (start < end && kAround.contains(text[start])) {
      ++start;
    }
    return at < start || at > end ? std::pair{at, at} : std::pair{start, end};
  }

  std::vector<std::size_t> stops(std::string_view text, std::size_t from, std::size_t to) {
    std::vector<std::size_t> out;
    to = std::min(to, text.size());
    for (std::size_t i = from; i <= to; ++i) {
      if (i == from || i == to || begins(text, i)) {
        out.push_back(i);
      }
    }
    return out;
  }

} // namespace viewer::flowing
