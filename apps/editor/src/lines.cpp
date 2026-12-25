#include "lines.h"

#include <algorithm>
#include <glib.h>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace editor {
  namespace {
    struct Line {
      std::string body;
      std::string ending; // "\n", "\r\n" or empty on the last line
      [[nodiscard]] bool blank() const { return body.find_first_not_of(" \t") == std::string::npos; }
      [[nodiscard]] std::size_t lead() const { return std::min(body.find_first_not_of(" \t"), body.size()); }
      [[nodiscard]] std::size_t size() const { return body.size() + ending.size(); }
    };

    // `count` bytes at `at` of a line became `text`.
    struct Splice {
      std::size_t at = 0, count = 0;
      std::string text;
    };

    // The lines first..last (inclusive).
    struct Block {
      std::size_t first = 0, last = 0;
    };

    Block touched(const Snapshot& text, Selection view) {
      Block block{text.lineAt(view.start()), text.lineAt(view.end())};
      if (block.last > block.first && view.end() == text.lineStart(block.last)) --block.last;
      return block;
    }

    std::vector<Line> read(const Snapshot& text, Block block) {
      std::vector<Line> lines;
      for (auto i = block.first; i <= block.last; ++i) {
        const auto a = text.lineStart(i);
        Line line{.body = text.read(a, text.lineStart(i + 1) - a), .ending = {}};
        const std::size_t ending = line.body.ends_with("\r\n") ? 2 : line.body.ends_with('\n') ? 1 : 0;
        line.ending = line.body.substr(line.body.size() - ending);
        line.body.resize(line.body.size() - ending);
        lines.push_back(std::move(line));
      }
      return lines;
    }

    std::string text(const std::vector<Line>& lines) {
      std::string out;
      for (const auto& line : lines) out += line.body + line.ending;
      return out;
    }

    // The ending the lines use, for one that gets a line after it.
    std::string newline(const std::vector<Line>& lines) {
      const auto it = std::ranges::find_if(lines, [](const Line& line) { return !line.ending.empty(); });
      return it == lines.end() ? "\n" : it->ending;
    }

    std::string_view trimmed(std::string_view s) {
      while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
      while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
      return s;
    }

    // Per line, the splices that make the edit, first to last.
    using Splices = std::vector<std::vector<Splice>>;

    // The markers as written, or without their inner space ("#x" for "# ").
    std::optional<std::vector<Splice>> uncomment(const Line& line, const LineRule& rule) {
      const std::string_view body = line.body;
      const auto lead = line.lead();
      for (const bool bare : {false, true}) {
        const auto open = bare ? trimmed(rule.open) : rule.open;
        const auto close = bare ? trimmed(rule.close) : rule.close;
        if (body.size() < lead + open.size() + close.size() || !body.substr(lead).starts_with(open) ||
            !body.ends_with(close)) continue;
        std::vector<Splice> out{{lead, open.size(), {}}};
        if (!close.empty()) out.push_back({body.size() - close.size(), close.size(), {}});
        return out;
      }
      return std::nullopt;
    }

    Splices comment(const std::vector<Line>& lines, const LineRule& rule) {
      Splices out(lines.size());
      if (rule.open.empty()) return out;
      const bool skipBlank = !std::ranges::all_of(lines, &Line::blank);
      const auto counts = [&](const Line& line) { return !skipBlank || !line.blank(); };
      bool all = true;
      std::size_t column = std::string::npos;
      for (std::size_t i = 0; i < lines.size(); ++i) {
        if (!counts(lines[i])) continue;
        column = std::min(column, lines[i].lead());
        if (auto taken = uncomment(lines[i], rule)) out[i] = std::move(*taken);
        else all = false;
      }
      if (all) return out;
      for (std::size_t i = 0; i < lines.size(); ++i) {
        out[i].clear();
        if (!counts(lines[i])) continue;
        out[i].push_back({column, 0, std::string(rule.open)});
        if (!rule.close.empty()) out[i].push_back({lines[i].body.size(), 0, std::string(rule.close)});
      }
      return out;
    }

    Splices shift(const std::vector<Line>& lines, bool in, std::string_view level) {
      Splices out(lines.size());
      const std::size_t width = level.starts_with('\t') ? 4 : level.size();
      for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto& body = lines[i].body;
        if (in) {
          if (!lines[i].blank() || lines.size() == 1) out[i].push_back({0, 0, std::string(level)});
          continue;
        }
        std::size_t count = 0;
        while (count < width && count < body.size() && body[count] == ' ') ++count;
        if (count < width && count < body.size() && body[count] == '\t') ++count; // up to the tab stop
        if (count) out[i].push_back({0, count, {}});
      }
      return out;
    }

    // Where a position of the line is after its splices. An `edge` that text is put at stays before it.
    std::size_t moved(std::size_t column, const std::vector<Splice>& splices, bool edge) {
      auto out = column;
      for (const auto& s : splices) {
        if (column < s.at || (edge && column == s.at && s.count == 0)) break;
        // Text put at the end of a line goes after a caret there.
        if (column == s.at && s.count == 0 && &s != &splices.front()) break;
        out = out - std::min(column - s.at, s.count) + s.text.size();
      }
      return out;
    }

    void sort(std::vector<Line>& lines) {
      std::vector<std::pair<std::string, Line>> keys;
      for (auto& line : lines) {
        const std::unique_ptr<gchar, decltype(&g_free)> fold(
            g_utf8_casefold(line.body.data(), static_cast<gssize>(line.body.size())), g_free);
        const std::unique_ptr<gchar, decltype(&g_free)> key(g_utf8_collate_key(fold.get(), -1), g_free);
        keys.emplace_back(key.get(), std::move(line));
      }
      std::ranges::stable_sort(keys, {}, [](const auto& entry) -> const std::string& { return entry.first; });
      for (std::size_t i = 0; i < lines.size(); ++i) lines[i] = std::move(keys[i].second);
    }

    // The last line can have no ending: it keeps none, whatever line comes last.
    void fixEndings(std::vector<Line>& lines, bool open, const std::string& ending) {
      for (std::size_t i = 0; i + 1 < lines.size(); ++i)
        if (lines[i].ending.empty()) lines[i].ending = ending;
      if (open) lines.back().ending.clear();
    }
  }

  bool severalLines(const Snapshot& text, Selection view) {
    const auto block = touched(text, view);
    return block.last > block.first;
  }

  bool editLines(desk::text::Document& document, Selection& view, LineEdit edit, const LineRule& rule) {
    const auto& doc = document.text();
    const auto block = touched(doc, view);
    auto lines = read(doc, block);
    const auto a = doc.lineStart(block.first), b = doc.lineStart(block.last + 1);
    const bool open = lines.back().ending.empty();
    Selection next = view;
    // Both ends of the selection, by what they become.
    const auto each = [&](auto place) { next = {place(view.anchor), place(view.caret)}; };
    const auto put = [&](std::size_t from, std::size_t to, const std::string& with) {
      auto shown = view;
      if (!document.replace({from, to}, with, shown)) return false;
      view = next;
      return true;
    };

    switch (edit) {
      case LineEdit::Comment:
      case LineEdit::Indent:
      case LineEdit::Outdent: {
        const auto splices = edit == LineEdit::Comment ? comment(lines, rule)
                                                       : shift(lines, edit == LineEdit::Indent, rule.indent);
        std::vector<std::size_t> starts{0}; // of the changed lines, from `a`
        auto changed = lines;
        for (std::size_t i = 0; i < lines.size(); ++i) {
          for (const auto& s : splices[i] | std::views::reverse) changed[i].body.replace(s.at, s.count, s.text);
          starts.push_back(starts.back() + changed[i].size());
        }
        const bool range = view.anchor != view.caret;
        each([&](std::size_t at) {
          if (at >= b && b > a && block.last < doc.lineAt(at)) return at - (b - a) + starts.back();
          const auto line = doc.lineAt(at);
          const auto i = line - block.first;
          const auto column = std::min(at - doc.lineStart(line), lines[i].body.size());
          return a + starts[i] + moved(column, splices[i], range && at == view.start());
        });
        return put(a, b, text(changed));
      }
      case LineEdit::MoveUp:
      case LineEdit::MoveDown: {
        const bool up = edit == LineEdit::MoveUp;
        if (up ? block.first == 0 : block.last + 1 >= doc.lines()) return false;
        const auto other = up ? block.first - 1 : block.last + 1;
        auto neighbour = read(doc, {other, other});
        const auto ending = newline(up ? neighbour : lines);
        const bool last = up ? open : neighbour.back().ending.empty();
        std::vector<Line> all;
        for (auto* part : {up ? &lines : &neighbour, up ? &neighbour : &lines})
          for (auto& line : *part) all.push_back(line);
        fixEndings(all, last, ending);
        const auto from = up ? doc.lineStart(other) : a;
        const auto shifted = up ? from : a + all.front().size();
        const auto size = text(all).size() - (up ? all.back() : all.front()).size();
        each([&](std::size_t at) { return shifted + std::min(at - a, size); });
        return put(from, up ? b : doc.lineStart(other + 1), text(all));
      }
      case LineEdit::Duplicate: {
        auto copy = lines;
        copy.insert(copy.end(), lines.begin(), lines.end());
        fixEndings(copy, open, newline(read(doc, {block.first ? block.first - 1 : 0, block.last})));
        const std::vector<Line> first(copy.begin(), copy.begin() + static_cast<std::ptrdiff_t>(lines.size()));
        const auto by = text(first).size();
        each([&](std::size_t at) { return at + by; });
        return put(a, b, text(copy));
      }
      case LineEdit::Delete: {
        // Without a line after it, the block takes the ending of the line before it along.
        auto from = a;
        if (open && block.first > 0) from -= read(doc, {block.first - 1, block.first - 1}).back().ending.size();
        const auto column = view.caret - doc.lineStart(doc.lineAt(view.caret));
        const bool below = block.last + 1 < doc.lines();
        std::size_t start = from, size = 0;
        if (below || block.first > 0) {
          const auto line = below ? block.last + 1 : block.first - 1;
          size = read(doc, {line, line}).back().body.size();
          if (!below) start = doc.lineStart(line);
        }
        auto caret = std::min(column, size);
        const auto old = below ? b : start;
        while (caret && !doc.boundary(old + caret)) --caret;
        next = {start + caret, start + caret};
        return put(from, b, {});
      }
      case LineEdit::Join: {
        const auto last = std::max(block.last, block.first + 1);
        if (last >= doc.lines()) return false;
        lines = read(doc, {block.first, last});
        std::string joined = lines.front().body;
        std::size_t seam = 0;
        for (std::size_t i = 1; i < lines.size(); ++i) {
          while (joined.ends_with(' ') || joined.ends_with('\t')) joined.pop_back();
          const auto rest = lines[i].body.substr(lines[i].lead());
          seam = joined.size();
          if (!joined.empty() && !rest.empty()) joined += ' ';
          joined += rest;
        }
        next = {a + seam, a + seam};
        return put(a, doc.lineStart(last + 1), joined + lines.back().ending);
      }
      case LineEdit::Sort: {
        if (lines.size() < 2) return false;
        const auto ending = newline(lines);
        sort(lines);
        fixEndings(lines, open, ending);
        const auto sorted = text(lines);
        next = view.anchor <= view.caret ? Selection{a, a + sorted.size()} : Selection{a + sorted.size(), a};
        return put(a, b, sorted);
      }
    }
    return false;
  }
}
