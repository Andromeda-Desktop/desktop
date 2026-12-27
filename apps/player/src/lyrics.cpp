#include "lyrics.h"

#include <algorithm>
#include <charconv>
#include <iterator>

namespace {
  std::string_view trimmed(std::string_view text) {
    constexpr std::string_view kSpace = " \t\r\n";
    const auto from = text.find_first_not_of(kSpace);
    return from == std::string_view::npos ? std::string_view() : text.substr(from, text.find_last_not_of(kSpace) - from + 1);
  }

  std::optional<double> number(std::string_view text) {
    double value = 0.0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc() && end == text.data() + text.size() && value >= 0.0 ? std::optional(value) : std::nullopt;
  }

  // "1:02", "01:02.34", "1:02:34" (a third part of up to three digits is a fraction), "1:01:02.3".
  std::optional<double> time(std::string_view text) {
    std::vector<std::string_view> parts;
    while (true) {
      const auto colon = text.find(':');
      parts.push_back(text.substr(0, colon));
      if (colon == std::string_view::npos) {
        break;
      }
      text.remove_prefix(colon + 1);
    }
    if (parts.size() < 2 || parts.size() > 3 || std::ranges::any_of(parts, [](std::string_view p) { return p.empty() || p.front() < '0' || p.front() > '9'; })) {
      return std::nullopt;
    }
    std::vector<double> values;
    for (const std::string_view part : parts) {
      if (const auto value = number(part)) {
        values.push_back(*value);
      } else {
        return std::nullopt;
      }
    }
    if (values.size() == 2) {
      return values[0] * 60.0 + values[1];
    }
    if (parts[2].contains('.')) {
      return values[0] * 3600.0 + values[1] * 60.0 + values[2];
    }
    double divisor = 1.0;
    for (std::size_t i = 0; i < parts[2].size(); ++i) {
      divisor *= 10.0;
    }
    return values[0] * 60.0 + values[1] + values[2] / divisor;
  }

  // Times of single words, <01:02.34>, between the words.
  std::string withoutWordTimes(std::string_view text) {
    std::string out;
    while (!text.empty()) {
      const auto open = text.find('<');
      const auto close = open == std::string_view::npos ? open : text.find('>', open);
      if (close == std::string_view::npos) {
        out += text;
        break;
      }
      out += text.substr(0, open);
      if (!time(text.substr(open + 1, close - open - 1)).has_value()) {
        out += text.substr(open, close - open + 1);
      } else if (out.ends_with(' ') && close + 1 < text.size() && text[close + 1] == ' ') {
        out.pop_back();
      }
      text.remove_prefix(close + 1);
    }
    return std::string(trimmed(out));
  }

  void tidy(std::vector<Lyrics::Line>& lines) {
    const auto [from, to] = std::ranges::unique(lines, [](const auto& a, const auto& b) { return a.text.empty() && b.text.empty(); });
    lines.erase(from, to);
    const auto words = [](const Lyrics::Line& line) { return !line.text.empty(); };
    lines.erase(std::ranges::find_if(lines.rbegin(), lines.rend(), words).base(), lines.end());
    lines.erase(lines.begin(), std::ranges::find_if(lines, words));
  }
} // namespace

std::optional<std::size_t> Lyrics::lineAt(double seconds) const {
  if (!timed) {
    return std::nullopt;
  }
  const auto next = std::ranges::upper_bound(lines, seconds, {}, &Line::at);
  return next != lines.begin() ? std::optional(static_cast<std::size_t>(next - lines.begin()) - 1) : std::nullopt;
}

Lyrics Lyrics::parse(std::string_view text) {
  if (text.starts_with("\xEF\xBB\xBF")) {
    text.remove_prefix(3);
  }
  Lyrics timed{.lines = {}, .timed = true};
  Lyrics plain;
  double offset = 0.0;
  while (!text.empty()) {
    const auto end = text.find_first_of("\r\n");
    std::string_view line = trimmed(text.substr(0, end));
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + (text.substr(end).starts_with("\r\n") ? 2 : 1));
    std::vector<double> times;
    bool tag = false;
    while (line.starts_with('[')) {
      const auto close = line.find(']');
      if (close == std::string_view::npos) {
        break;
      }
      const std::string_view inside = line.substr(1, close - 1);
      if (const auto at = time(inside)) {
        times.push_back(*at);
      } else if (const auto colon = inside.find(':'); times.empty() && colon != std::string_view::npos && close + 1 == line.size()) {
        tag = true; // [ar:], [ti:], [length:] …
        if (inside.substr(0, colon) == "offset") {
          std::string_view value = trimmed(inside.substr(colon + 1));
          const bool later = value.starts_with('-');
          if (value.starts_with('+') || later) {
            value.remove_prefix(1);
          }
          offset = number(value).value_or(0.0) / 1000.0 * (later ? -1.0 : 1.0); // positive: the words come earlier
        }
      } else {
        break; // "[Chorus]"
      }
      line = trimmed(line.substr(close + 1));
    }
    if (tag) {
      continue;
    }
    const std::string words = withoutWordTimes(line);
    for (const double at : times) {
      timed.lines.push_back({.at = at, .text = words});
    }
    if (times.empty()) {
      plain.lines.push_back({.text = std::string(line)});
    }
  }
  if (timed.lines.empty()) {
    tidy(plain.lines);
    return plain;
  }
  for (Line& line : timed.lines) {
    line.at = std::max(0.0, line.at - offset);
  }
  std::ranges::stable_sort(timed.lines, {}, &Line::at);
  // Every line at 0:00: a file that only looks timed.
  if (timed.lines.size() > 1 && timed.lines.back().at <= 0.0) {
    for (Line& line : timed.lines) {
      line.at = -1.0;
    }
    timed.timed = false;
  }
  tidy(timed.lines);
  return timed;
}
