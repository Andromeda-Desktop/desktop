#include "dbus/picture_text/picture_text.h"

#include <algorithm>
#include <cmath>
#include <glib.h>
#include <limits>
#include <string_view>

namespace picture_text {

  namespace {
    Point centre(const Quad& q) {
      return {(q[0].x + q[1].x + q[2].x + q[3].x) / 4.0F, (q[0].y + q[1].y + q[2].y + q[3].y) / 4.0F};
    }

    float length(Point a, Point b) { return std::hypot(b.x - a.x, b.y - a.y); }

    float height(const Quad& q) { return (length(q[0], q[3]) + length(q[1], q[2])) / 2.0F; }

    // Beside `a` on its baseline, as a price stands beside its dish.
    bool sameRow(const Quad& a, const Quad& b) {
      float ux = a[1].x - a[0].x + a[2].x - a[3].x;
      float uy = a[1].y - a[0].y + a[2].y - a[3].y;
      const float norm = std::hypot(ux, uy);
      if (norm <= 0.0F) {
        return false;
      }
      ux /= norm;
      uy /= norm;
      const Point from = centre(a);
      const Point to = centre(b);
      const float along = (to.x - from.x) * ux + (to.y - from.y) * uy;
      const float across = (to.y - from.y) * ux - (to.x - from.x) * uy;
      return along > 0.0F && std::abs(across) < std::min(height(a), height(b)) / 2.0F;
    }

    gunichar firstChar(std::string_view text) {
      return g_utf8_get_char_validated(text.data(), static_cast<gssize>(text.size()));
    }

    std::size_t lastStart(std::string_view text) {
      std::size_t at = text.size() - 1;
      while (at > 0 && (static_cast<unsigned char>(text[at]) & 0xC0U) == 0x80U) {
        --at;
      }
      return at;
    }

    // Chinese and Japanese are written without spaces.
    bool unspaced(gunichar c) {
      return (c >= 0x3000 && c <= 0x30FF) || (c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF)
          || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFF9F) || (c >= 0x20000 && c <= 0x3FFFF);
    }

    // Joins `next` to `out`, both not empty, inside one block without its line break.
    void flow(std::string& out, std::string_view next) {
      const std::size_t at = lastStart(out);
      const gunichar last = firstChar(std::string_view(out).substr(at));
      const gunichar first = firstChar(next);
      const bool hyphen = last == '-' || last == 0x2010 || last == 0x00AD;
      const std::string_view before = std::string_view(out).substr(0, at);
      if (hyphen && !before.empty() && g_unichar_isalpha(first)
          && g_unichar_isalpha(firstChar(before.substr(lastStart(before))))) {
        out.erase(at);
      } else if (!(unspaced(last) && unspaced(first))) {
        out += ' ';
      }
      out += next;
    }

    float cross(Point a, Point b, Point p) { return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x); }

    bool contains(const Quad& q, Point p) {
      bool left = false;
      bool right = false;
      for (std::size_t i = 0; i < q.size(); ++i) {
        const float side = cross(q[i], q[(i + 1) % q.size()], p);
        left = left || side < 0.0F;
        right = right || side > 0.0F;
      }
      return left != right;
    }

    float toSegment(Point a, Point b, Point p) {
      const float dx = b.x - a.x;
      const float dy = b.y - a.y;
      const float square = dx * dx + dy * dy;
      const float t = square > 0.0F ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / square, 0.0F, 1.0F) : 0.0F;
      return std::hypot(p.x - (a.x + t * dx), p.y - (a.y + t * dy));
    }

    float distance(const Quad& q, Point p) {
      if (contains(q, p)) {
        return 0.0F;
      }
      float best = std::numeric_limits<float>::max();
      for (std::size_t i = 0; i < q.size(); ++i) {
        best = std::min(best, toSegment(q[i], q[(i + 1) % q.size()], p));
      }
      return best;
    }

    // The words of line `i` that the range holds, as a line of their own.
    Line part(std::span<const Line> lines, const Range& range, std::size_t i) {
      const Line& line = lines[i];
      const std::size_t first = i == range.first.line ? range.first.word : 0;
      const std::size_t last = i == range.last.line ? range.last.word : line.words.size() - 1;
      const Word& from = line.words[first];
      const Word& to = line.words[last];
      return {.number = line.number,
              .block = line.block,
              .quad = {from.quad[0], to.quad[1], to.quad[2], from.quad[3]},
              .text = line.text.substr(from.start, to.end - from.start),
              .words = {},
              .confidence = line.confidence,
              .read = line.read};
    }

    std::vector<Line> parts(std::span<const Line> lines, const Range& range) {
      std::vector<Line> out;
      for (std::size_t i = range.first.line; i <= range.last.line && i < lines.size(); ++i) {
        if (!lines[i].words.empty()) {
          out.push_back(part(lines, range, i));
        }
      }
      return out;
    }
  } // namespace

  std::string joined(std::span<const Line> lines, bool keepBreaks) {
    std::string out;
    const Line* previous = nullptr;
    for (const Line& line : lines) {
      if (line.text.empty()) {
        continue;
      }
      if (previous == nullptr) {
        out = line.text;
      } else if (sameRow(previous->quad, line.quad)) {
        out += '\t';
        out += line.text;
      } else if (previous->block != line.block) {
        out += "\n\n";
        out += line.text;
      } else if (keepBreaks) {
        out += '\n';
        out += line.text;
      } else {
        flow(out, line.text);
      }
      previous = &line;
    }
    return out;
  }

  std::size_t rows(std::span<const Quad> lines) {
    std::size_t count = lines.empty() ? 0 : 1;
    for (std::size_t i = 1; i < lines.size(); ++i) {
      count += sameRow(lines[i - 1], lines[i]) ? 0 : 1;
    }
    return count;
  }

  std::optional<Position> wordAt(std::span<const Line> lines, Point point) {
    for (std::size_t i = 0; i < lines.size(); ++i) {
      for (std::size_t w = 0; w < lines[i].words.size(); ++w) {
        if (contains(lines[i].words[w].quad, point)) {
          return Position{.line = i, .word = w};
        }
      }
    }
    return std::nullopt;
  }

  std::optional<Position> wordNear(std::span<const Line> lines, Point point) {
    std::optional<Position> best;
    float closest = std::numeric_limits<float>::max();
    for (std::size_t i = 0; i < lines.size(); ++i) {
      for (std::size_t w = 0; w < lines[i].words.size(); ++w) {
        const float d = distance(lines[i].words[w].quad, point);
        if (d < closest) {
          closest = d;
          best = Position{.line = i, .word = w};
        }
      }
    }
    return best;
  }

  Range between(std::span<const Line> lines, Position anchor, Position focus, Unit unit) {
    Range range{.first = std::min(anchor, focus), .last = std::max(anchor, focus)};
    if (unit == Unit::Line) {
      range.first.word = 0;
      range.last.word = lines[range.last.line].words.size() - 1;
    }
    return range;
  }

  std::optional<Range> everything(std::span<const Line> lines) {
    std::optional<Range> range;
    for (std::size_t i = 0; i < lines.size(); ++i) {
      if (lines[i].words.empty()) {
        continue;
      }
      if (!range) {
        range = Range{.first = {.line = i, .word = 0}, .last = {}};
      }
      range->last = {.line = i, .word = lines[i].words.size() - 1};
    }
    return range;
  }

  std::vector<Quad> outlines(std::span<const Line> lines, const Range& range) {
    std::vector<Quad> out;
    for (const Line& line : parts(lines, range)) {
      out.push_back(line.quad);
    }
    return out;
  }

  std::string textOf(std::span<const Line> lines, const Range& range, bool keepBreaks) {
    return joined(parts(lines, range), keepBreaks);
  }

  Turned turned(const Quad& quad, float scale) {
    const float width = length(quad[0], quad[1]) * scale;
    const float height = length(quad[0], quad[3]) * scale;
    const Point middle = centre(quad);
    return {
        .x = middle.x * scale - width / 2.0F,
        .y = middle.y * scale - height / 2.0F,
        .width = width,
        .height = height,
        .radians = std::atan2(quad[1].y - quad[0].y, quad[1].x - quad[0].x),
    };
  }

  bool touches(const Quad& quad, const Box& box) {
    const auto [left, right] = std::ranges::minmax(quad, {}, &Point::x);
    const auto [top, bottom] = std::ranges::minmax(quad, {}, &Point::y);
    return left.x < box.right && right.x > box.left && top.y < box.bottom && bottom.y > box.top;
  }

  std::optional<Quad> cut(const Quad& quad, const Box& box) {
    const auto mix = [](Point a, Point b, float t) { return Point{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t}; };
    const Point from = mix(quad[0], quad[3], 0.5F);
    const Point to = mix(quad[1], quad[2], 0.5F);
    float first = 0.0F;
    float last = 1.0F;
    const auto clip = [&first, &last](float start, float end, float low, float high) {
      const float run = end - start;
      if (run == 0.0F) {
        return start >= low && start < high;
      }
      const auto [enter, leave] = std::minmax({(low - start) / run, (high - start) / run});
      first = std::max(first, enter);
      last = std::min(last, leave);
      return first < last;
    };
    if (!clip(from.x, to.x, box.left, box.right) || !clip(from.y, to.y, box.top, box.bottom)) {
      return std::nullopt;
    }
    return Quad{mix(quad[0], quad[1], first), mix(quad[0], quad[1], last), mix(quad[3], quad[2], last),
                mix(quad[3], quad[2], first)};
  }

  std::vector<Line> within(std::span<const Line> lines, const Box& box) {
    const auto inside = [&box](const Quad& quad) {
      const Point c = centre(quad);
      return c.x >= box.left && c.x < box.right && c.y >= box.top && c.y < box.bottom;
    };
    std::vector<Line> out;
    for (std::size_t i = 0; i < lines.size(); ++i) {
      const Line& line = lines[i];
      if (line.words.empty()) {
        if (!line.text.empty() && inside(line.quad)) {
          out.push_back(line);
        }
        continue;
      }
      const auto first = std::ranges::find_if(line.words, inside, &Word::quad);
      if (first == line.words.end()) {
        continue;
      }
      const auto last = std::ranges::find_last_if(line.words, inside, &Word::quad).begin();
      const auto index = [&line](auto word) { return static_cast<std::size_t>(word - line.words.begin()); };
      out.push_back(part(lines, {.first = {.line = i, .word = index(first)}, .last = {.line = i, .word = index(last)}}, i));
    }
    return out;
  }

  std::optional<std::uint32_t> blockAt(std::span<const Line> lines, Point point) {
    const auto line = std::ranges::find_if(lines, [point](const Quad& quad) { return contains(quad, point); }, &Line::quad);
    return line == lines.end() ? std::nullopt : std::optional(line->block);
  }

} // namespace picture_text
