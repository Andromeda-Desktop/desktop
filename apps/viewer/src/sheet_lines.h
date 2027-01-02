#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Where the rows and columns of a sheet stand, as `Book::lines` in andromeda-office/sheet/src/book.rs writes it.
namespace viewer::sheet {

  inline constexpr std::uint32_t kRows = 1048576;
  inline constexpr std::uint32_t kColumns = 16384;

  struct Cell {
    std::uint32_t row = 0;
    std::uint32_t column = 0;
    bool operator==(const Cell&) const = default;
  };

  // With both corners in it.
  struct Range {
    Cell from;
    Cell to;
    bool operator==(const Range&) const = default;
    [[nodiscard]] bool holds(Cell c) const { return c.row >= from.row && c.row <= to.row && c.column >= from.column && c.column <= to.column; }
    [[nodiscard]] bool meets(const Range& o) const {
      return from.row <= o.to.row && o.from.row <= to.row && from.column <= o.to.column && o.from.column <= to.column;
    }
    [[nodiscard]] bool single() const { return from == to; }
    [[nodiscard]] bool wholeRows() const { return from.column == 0 && to.column == kColumns - 1; }
    [[nodiscard]] bool wholeColumns() const { return from.row == 0 && to.row == kRows - 1; }
    [[nodiscard]] static Range between(Cell a, Cell b) {
      return {{std::min(a.row, b.row), std::min(a.column, b.column)}, {std::max(a.row, b.row), std::max(a.column, b.column)}};
    }
    [[nodiscard]] Range with(const Range& o) const {
      return {{std::min(from.row, o.from.row), std::min(from.column, o.from.column)}, {std::max(to.row, o.to.row), std::max(to.column, o.to.column)}};
    }
  };

  // Rows or columns: most have the usual size, and those with one of their own are listed in order.
  class Lines {
  public:
    Lines() = default;
    Lines(float usual, std::uint32_t count) : m_usual(std::max(usual, 0.0F)), m_count(count) {}

    void add(std::uint32_t line, float size) {
      if (line >= m_count || (!m_own.empty() && line <= m_own.back().line)) {
        return;
      }
      m_own.push_back({.line = line, .start = start(line), .size = std::isfinite(size) ? std::max(size, 0.0F) : 0.0F});
    }

    [[nodiscard]] std::uint32_t count() const { return m_count; }
    // Pixels of the unzoomed sheet before a line.
    [[nodiscard]] double start(std::uint32_t line) const {
      const auto after = std::ranges::lower_bound(m_own, line, {}, &Own::line);
      if (after == m_own.begin()) {
        return static_cast<double>(line) * m_usual;
      }
      const Own& before = *std::prev(after);
      return before.start + before.size + static_cast<double>(line - before.line - 1) * m_usual;
    }
    [[nodiscard]] float size(std::uint32_t line) const {
      const auto at = std::ranges::lower_bound(m_own, line, {}, &Own::line);
      return at != m_own.end() && at->line == line ? at->size : m_usual;
    }
    // The line that stands there; a hidden one never does.
    [[nodiscard]] std::uint32_t at(double place) const {
      if (place <= 0.0) {
        return shown(0, true);
      }
      // The last of its own that starts at or before it.
      const auto after = std::ranges::upper_bound(m_own, place, {}, &Own::start);
      double from = 0.0;
      std::uint32_t line = 0;
      if (after != m_own.begin()) {
        const Own& before = *std::prev(after);
        if (place < before.start + before.size) {
          return before.line;
        }
        from = before.start + before.size;
        line = before.line + 1;
      }
      const double more = m_usual > 0.0F ? std::floor((place - from) / m_usual) : 0.0;
      return static_cast<std::uint32_t>(std::min<double>(line + more, m_count - 1));
    }
    // This line, or the next one that isn't hidden that way; this one when there is none.
    [[nodiscard]] std::uint32_t shown(std::uint32_t line, bool forward) const {
      if (m_usual <= 0.0F) { // all but a few are hidden
        auto at = std::ranges::lower_bound(m_own, line, {}, &Own::line);
        if (forward) {
          at = std::find_if(at, m_own.end(), [](const Own& o) { return o.size > 0.0F; });
          return at != m_own.end() ? at->line : line;
        }
        if (at != m_own.end() && at->line == line && at->size > 0.0F) {
          return line;
        }
        while (at != m_own.begin()) {
          if ((--at)->size > 0.0F) {
            return at->line;
          }
        }
        return line;
      }
      for (std::uint32_t l = line; l < m_count; forward ? ++l : --l) {
        if (size(l) > 0.0F) {
          return l;
        }
        if (!forward && l == 0) {
          break;
        }
      }
      return line;
    }

  private:
    struct Own {
      std::uint32_t line = 0;
      double start = 0.0;
      float size = 0.0F;
    };
    float m_usual = 0.0F;
    std::uint32_t m_count = 1;
    std::vector<Own> m_own;
  };

  struct Layout {
    Lines rows;
    Lines columns;
    std::vector<Range> merged;

    // The cell, with those that are one with it.
    [[nodiscard]] Range whole(Cell c) const {
      for (const Range& m : merged) {
        if (m.holds(c)) {
          return m;
        }
      }
      return {c, c};
    }
    // Grown until it cuts no merged cells.
    [[nodiscard]] Range whole(Range r) const {
      if (r.wholeRows() || r.wholeColumns()) {
        return r;
      }
      for (bool again = true; again;) {
        again = false;
        for (const Range& m : merged) {
          if (m.meets(r) && r.with(m) != r) {
            r = r.with(m);
            again = true;
          }
        }
      }
      return r;
    }
  };

  [[nodiscard]] inline std::optional<Layout> readLayout(std::span<const std::uint8_t> bytes) {
    constexpr std::size_t kHead = 20;
    const auto get = [&]<typename T>(std::size_t at, T) {
      T v{};
      std::memcpy(&v, bytes.data() + at, sizeof(T));
      return v;
    };
    if (bytes.size() < kHead) {
      return std::nullopt;
    }
    const std::uint64_t rows = get(8, std::uint32_t{});
    const std::uint64_t columns = get(12, std::uint32_t{});
    const std::uint64_t merged = get(16, std::uint32_t{});
    if (bytes.size() < kHead + (rows + columns) * 8 + merged * 16) {
      return std::nullopt;
    }
    Layout out{.rows = Lines(get(0, float{}), kRows), .columns = Lines(get(4, float{}), kColumns), .merged = {}};
    std::size_t at = kHead;
    for (std::uint64_t i = 0; i < rows + columns; ++i, at += 8) {
      (i < rows ? out.rows : out.columns).add(get(at, std::uint32_t{}), get(at + 4, float{}));
    }
    for (std::uint64_t i = 0; i < merged; ++i, at += 16) {
      out.merged.push_back({{get(at, std::uint32_t{}), get(at + 4, std::uint32_t{})}, {get(at + 8, std::uint32_t{}), get(at + 12, std::uint32_t{})}});
    }
    return out;
  }

  [[nodiscard]] inline std::string columnName(std::uint32_t column) {
    std::string out;
    for (std::uint32_t n = column + 1; n > 0; n = (n - 1) / 26) {
      out.insert(out.begin(), static_cast<char>('A' + (n - 1) % 26));
    }
    return out;
  }
  [[nodiscard]] inline std::string cellName(Cell c) { return columnName(c.column) + std::to_string(c.row + 1); }
  [[nodiscard]] inline std::string rangeName(const Range& r) {
    if (r.wholeColumns()) {
      return columnName(r.from.column) + ":" + columnName(r.to.column);
    }
    if (r.wholeRows()) {
      return std::to_string(r.from.row + 1) + ":" + std::to_string(r.to.row + 1);
    }
    return r.single() ? cellName(r.from) : cellName(r.from) + ":" + cellName(r.to);
  }

} // namespace viewer::sheet
