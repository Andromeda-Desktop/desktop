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
    bool sameRow(const Line& a, const Line& b) {
      float ux = a.quad[1].x - a.quad[0].x + a.quad[2].x - a.quad[3].x;
      float uy = a.quad[1].y - a.quad[0].y + a.quad[2].y - a.quad[3].y;
      const float norm = std::hypot(ux, uy);
      if (norm <= 0.0F) {
        return false;
      }
      ux /= norm;
      uy /= norm;
      const Point from = centre(a.quad);
      const Point to = centre(b.quad);
      const float along = (to.x - from.x) * ux + (to.y - from.y) * uy;
      const float across = (to.y - from.y) * ux - (to.x - from.x) * uy;
      return along > 0.0F && std::abs(across) < std::min(height(a.quad), height(b.quad)) / 2.0F;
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
              .confidence = line.confidence};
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
      } else if (sameRow(*previous, line)) {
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

} // namespace picture_text
