#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// The rolling text of live captions. It breaks its own lines, so that final words keep their place: a line takes more
// words at its end only, and the window never scrolls back when the running end gets shorter.
class CaptionText {
public:
  // The width of a piece of one line.
  using Measure = std::function<float(std::string_view)>;
  struct Line {
    std::string final;
    std::string running;
    bool operator==(const Line&) const = default;
  };

  // Lays the kept text out again: a new width, font size or number of lines.
  void setWrap(float width, Measure measure, std::size_t lines);
  // Words that never change again; they come after all words before them.
  void append(std::string_view text);
  // The words that may still change; they replace the ones before.
  void setRunning(std::string text);
  void clear();
  // What shows, oldest first: at most the set number of lines.
  [[nodiscard]] std::vector<Line> view();

private:
  [[nodiscard]] bool fits(std::string_view line) const;
  void wrap(std::vector<std::string>& lines, std::string_view text) const;

  Measure m_measure;
  float m_width = 0.0F;
  std::size_t m_count = 2;
  // The end of the final text, kept to lay it out again.
  std::string m_recent;
  std::vector<std::string> m_lines;
  std::string m_running;
  // Lines no longer kept before m_lines, and the first line that shows, both counted from the start.
  std::size_t m_dropped = 0;
  std::size_t m_top = 0;
};
