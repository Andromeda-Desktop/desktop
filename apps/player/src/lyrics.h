#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The words of a song: lines with the second each is sung at (LRC), or plain text.
struct Lyrics {
  struct Line {
    double at = -1.0; // seconds; below 0 without times
    std::string text; // empty: a pause
    bool operator==(const Line&) const = default;
  };
  std::vector<Line> lines;
  bool timed = false;
  bool operator==(const Lyrics&) const = default;

  [[nodiscard]] bool empty() const noexcept { return lines.empty(); }
  // The line sung at `seconds`; nullopt before the first one and without times.
  [[nodiscard]] std::optional<std::size_t> lineAt(double seconds) const;

  // LRC, with one or more times before a line, times of single words (dropped) and an [offset:]; anything else is plain
  // text. Blank lines at both ends go, and of several blank ones in between one stays.
  [[nodiscard]] static Lyrics parse(std::string_view text);
};
