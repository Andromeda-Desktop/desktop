#include "links.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <glib.h>
#include <memory>

namespace viewer::links {

  namespace {
    constexpr std::size_t kRow = sizeof(RectF) + 4 * sizeof(std::uint32_t);
    constexpr std::uint32_t kPage = 0; // preview::kLink*
    constexpr std::uint32_t kAddress = 1;

    std::string_view trimmed(std::string_view text) {
      constexpr std::string_view kSpace = " \t\r\n";
      const std::size_t first = text.find_first_not_of(kSpace);
      return first == std::string_view::npos ? std::string_view{} : text.substr(first, text.find_last_not_of(kSpace) - first + 1);
    }

    // Small letters, one space between words, no numbers and dots at the ends: how a name reads in a list of contents.
    std::string plain(std::string_view text) {
      const std::unique_ptr<char, decltype(&g_free)> folded(g_utf8_casefold(text.data(), static_cast<gssize>(text.size())), &g_free);
      std::string out;
      for (const char* at = folded.get(); *at != '\0'; at = g_utf8_next_char(at)) {
        if (g_unichar_isspace(g_utf8_get_char(at)) != 0) {
          if (!out.empty() && out.back() != ' ') {
            out += ' ';
          }
        } else {
          out.append(at, g_utf8_next_char(at));
        }
      }
      const auto filler = [](std::string_view tail) {
        const gunichar c = g_utf8_get_char(tail.data());
        return c == ' ' || c == '.' || c == 0x2026 || g_unichar_isdigit(c) != 0;
      };
      while (!out.empty()) {
        const char* last = g_utf8_prev_char(out.data() + out.size());
        if (!filler(last)) {
          break;
        }
        out.erase(static_cast<std::size_t>(last - out.data()));
      }
      std::size_t first = 0;
      while (first < out.size() && filler(std::string_view(out).substr(first))) {
        first += static_cast<std::size_t>(g_utf8_next_char(out.data() + first) - (out.data() + first));
      }
      return out.substr(first);
    }

    // A number in the digits of any script.
    std::optional<std::size_t> number(std::string_view text) {
      std::size_t out = 0;
      const char* end = text.data() + text.size();
      for (const char* at = text.data(); at < end; at = g_utf8_next_char(at)) {
        const gint digit = g_unichar_digit_value(g_utf8_get_char(at));
        if (digit < 0 || out > 10'000'000) {
          return std::nullopt;
        }
        out = out * 10 + static_cast<std::size_t>(digit);
      }
      return text.empty() ? std::nullopt : std::optional(out);
    }
  } // namespace

  std::vector<PageLink> read(std::span<const std::uint8_t> bytes, std::size_t count) {
    std::vector<PageLink> out;
    if (count > bytes.size() / kRow) {
      return out;
    }
    std::size_t text = count * kRow;
    for (std::size_t r = 0; r < count; ++r) {
      PageLink link;
      std::uint32_t v[4];
      std::memcpy(&link.area, bytes.data() + r * kRow, sizeof(RectF));
      std::memcpy(v, bytes.data() + r * kRow + sizeof(RectF), sizeof(v));
      link.id = v[2];
      if (v[0] == kPage) {
        link.goal.to = LinkGoal::Place{.page = v[1], .down = std::bit_cast<float>(v[3])};
      } else if (v[0] == kAddress && v[1] <= bytes.size() - text) {
        link.goal.to = std::string(reinterpret_cast<const char*>(bytes.data()) + text, v[1]);
        text += v[1];
      } else {
        continue;
      }
      out.push_back(std::move(link));
    }
    return out;
  }

  std::vector<std::uint8_t> bytes(const std::vector<RectF>& areas, const LinkGoal& goal) {
    const auto* place = std::get_if<LinkGoal::Place>(&goal.to);
    const std::string_view address = place == nullptr ? std::string_view(std::get<std::string>(goal.to)) : std::string_view{};
    const float down = place != nullptr ? place->down : -1.0F;
    const auto count = static_cast<std::uint32_t>(areas.size());
    std::vector<std::uint8_t> out(sizeof(down) + sizeof(count) + areas.size() * sizeof(RectF));
    std::memcpy(out.data(), &down, sizeof(down));
    std::memcpy(out.data() + sizeof(down), &count, sizeof(count));
    if (!areas.empty()) {
      std::memcpy(out.data() + sizeof(down) + sizeof(count), areas.data(), areas.size() * sizeof(RectF));
    }
    out.insert(out.end(), address.begin(), address.end());
    return out;
  }

  bool opens(std::string_view address) { return address.starts_with("https://") || address.starts_with("http://") || address.starts_with("mailto:"); }

  std::string shown(std::string_view address) { return std::string(address.starts_with("mailto:") ? address.substr(7) : address); }

  std::optional<std::string> address(std::string_view text) {
    text = trimmed(text);
    if (text.find_first_of(" \t\r\n") != std::string_view::npos) {
      return std::nullopt;
    }
    if (opens(text)) {
      return text.ends_with("://") || text.ends_with(':') ? std::nullopt : std::optional(std::string(text));
    }
    const std::size_t at = text.find('@');
    const std::string_view rest = at == std::string_view::npos ? text : text.substr(at + 1);
    const std::string_view host = rest.substr(0, rest.find_first_of("/?#:"));
    if (at == 0 || (rest.size() > host.size() + 1 && rest[host.size()] == ':' && (rest[host.size() + 1] < '0' || rest[host.size() + 1] > '9'))) {
      return std::nullopt; // only a port follows a host like this
    }
    // The last part of a host is letters: 3.14 and "end." are none.
    const std::size_t dot = host.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || host.size() - dot < 3
        || std::ranges::any_of(host.substr(dot + 1), [](char c) { return (static_cast<unsigned char>(c) < 0x80) && g_ascii_isalpha(c) == 0; })) {
      return std::nullopt;
    }
    return (at == std::string_view::npos ? "https://" : "mailto:") + std::string(text);
  }

  std::vector<Offer> offers(std::string_view typed, std::string_view on, std::size_t pages, const Chapters& chapters, std::size_t most) {
    std::vector<Offer> out;
    typed = trimmed(typed);
    if (const auto page = number(typed); page && *page >= 1 && *page <= pages) {
      out.push_back({.goal = {LinkGoal::Place{.page = *page - 1}}, .chapter = {}, .meant = true});
    }
    if (const auto to = address(typed)) {
      out.push_back({.goal = {*to}, .chapter = {}, .meant = true});
    }
    // How well a chapter fits: 3 its name, 2 it begins so, 1 it is in there.
    const std::string asked = plain(typed.empty() ? on : typed);
    const auto fits = [&](const Chapter& c) {
      const std::string name = plain(c.title);
      if (asked.empty() || name.empty()) {
        return typed.empty() ? 1 : c.title.find(typed) != std::string::npos ? 1 : 0;
      }
      return name == asked ? 3 : name.starts_with(asked) ? 2 : typed.empty() || name.find(asked) != std::string::npos ? 1 : 0;
    };
    std::vector<std::pair<int, const Chapter*>> found;
    for (const Chapter& c : chapters) {
      if (const int fit = c.page && *c.page < pages ? fits(c) : 0; fit > 0) {
        found.emplace_back(fit, &c);
      }
    }
    std::ranges::stable_sort(found, std::greater{}, [](const auto& f) { return f.first; });
    for (const auto& [fit, chapter] : found) {
      if (out.size() >= most) {
        break;
      }
      out.push_back({.goal = {LinkGoal::Place{.page = *chapter->page, .down = chapter->down}}, .chapter = chapter->title, .meant = !typed.empty() || (fit == 3 && !asked.empty())});
    }
    if (out.size() > most) {
      out.resize(most);
    }
    return out;
  }

} // namespace viewer::links
