#include "notes/merge.h"

#include "notes/note.h"

#include <algorithm>
#include <cstddef>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace desk::notes {

  namespace {

    constexpr std::size_t kUnmatched = static_cast<std::size_t>(-1);
    // Edit distance up to which the diff is exact; past it, lines unique to both sides anchor smaller pieces.
    constexpr std::ptrdiff_t kExactDistance = 1024;

    using Pairs = std::vector<std::pair<std::size_t, std::size_t>>;
    using Ids = std::span<const int>;

    struct Text {
      std::string_view content;
      std::string_view ending;
    };

    std::vector<Text> split(std::string_view text) {
      std::vector<Text> lines;
      for (std::size_t start = 0; start < text.size();) {
        const std::size_t newline = text.find('\n', start);
        if (newline == std::string_view::npos) {
          lines.push_back({text.substr(start), {}});
          break;
        }
        const std::size_t cut = newline > start && text[newline - 1] == '\r' ? newline - 1 : newline;
        lines.push_back({text.substr(start, cut - start), text.substr(cut, newline + 1 - cut)});
        start = newline + 1;
      }
      return lines;
    }

    // Myers' greedy diff; false when the two differ by more than kExactDistance.
    bool exactPairs(Ids a, Ids b, std::size_t aAt, std::size_t bAt, Pairs& out) {
      const auto n = static_cast<std::ptrdiff_t>(a.size());
      const auto m = static_cast<std::ptrdiff_t>(b.size());
      const std::ptrdiff_t limit = std::min(n + m, kExactDistance);
      std::vector<std::ptrdiff_t> v(static_cast<std::size_t>(2 * limit + 3), 0);
      std::vector<std::vector<std::ptrdiff_t>> trace;
      const auto at = [&](std::ptrdiff_t k) -> std::ptrdiff_t& { return v[static_cast<std::size_t>(k + limit + 1)]; };
      for (std::ptrdiff_t d = 0; d <= limit; ++d) {
        trace.emplace_back(v.begin() + (limit - d), v.begin() + (limit + d + 3));
        for (std::ptrdiff_t k = -d; k <= d; k += 2) {
          std::ptrdiff_t x = k == -d || (k != d && at(k - 1) < at(k + 1)) ? at(k + 1) : at(k - 1) + 1;
          std::ptrdiff_t y = x - k;
          while (x < n && y < m && a[static_cast<std::size_t>(x)] == b[static_cast<std::size_t>(y)]) {
            ++x;
            ++y;
          }
          at(k) = x;
          if (x < n || y < m) {
            continue;
          }
          Pairs found;
          const auto take = [&](std::ptrdiff_t fromX, std::ptrdiff_t fromY) {
            while (x > fromX && y > fromY) {
              --x;
              --y;
              found.emplace_back(aAt + static_cast<std::size_t>(x), bAt + static_cast<std::size_t>(y));
            }
          };
          for (std::ptrdiff_t back = d; back > 0; --back) {
            const auto& row = trace[static_cast<std::size_t>(back)];
            const auto old = [&](std::ptrdiff_t line) { return row[static_cast<std::size_t>(line + back + 1)]; };
            const std::ptrdiff_t line = x - y;
            const bool down = line == -back || (line != back && old(line - 1) < old(line + 1));
            const std::ptrdiff_t previous = down ? line + 1 : line - 1;
            const std::ptrdiff_t previousX = old(previous);
            const std::ptrdiff_t startX = down ? previousX : previousX + 1;
            take(startX, startX - line);
            x = previousX;
            y = previousX - previous;
          }
          take(0, 0);
          out.insert(out.end(), found.rbegin(), found.rend());
          return true;
        }
      }
      return false;
    }

    void matchPairs(Ids a, Ids b, std::size_t aAt, std::size_t bAt, Pairs& out);

    // The longest run, in both orders, of lines that occur once on each side.
    Pairs anchors(Ids a, Ids b) {
      struct Seen {
        std::size_t inA = 0;
        std::size_t inB = 0;
        std::size_t at = 0;
      };
      std::unordered_map<int, Seen> seen;
      for (const int id : a) {
        ++seen[id].inA;
      }
      for (std::size_t j = 0; j < b.size(); ++j) {
        Seen& entry = seen[b[j]];
        ++entry.inB;
        entry.at = j;
      }
      Pairs unique;
      for (std::size_t i = 0; i < a.size(); ++i) {
        const Seen& entry = seen[a[i]];
        if (entry.inA == 1 && entry.inB == 1) {
          unique.emplace_back(i, entry.at);
        }
      }
      std::vector<std::size_t> tails;
      std::vector<std::size_t> previous(unique.size(), kUnmatched);
      for (std::size_t i = 0; i < unique.size(); ++i) {
        const auto place = std::ranges::lower_bound(tails, unique[i].second, {}, [&](std::size_t tail) {
          return unique[tail].second;
        });
        if (place != tails.begin()) {
          previous[i] = *(place - 1);
        }
        if (place == tails.end()) {
          tails.push_back(i);
        } else {
          *place = i;
        }
      }
      Pairs run;
      for (std::size_t i = tails.empty() ? kUnmatched : tails.back(); i != kUnmatched; i = previous[i]) {
        run.push_back(unique[i]);
      }
      std::ranges::reverse(run);
      return run;
    }

    // A common subsequence of a and b as index pairs in order, appended to out.
    void matchPairs(Ids a, Ids b, std::size_t aAt, std::size_t bAt, Pairs& out) {
      std::size_t head = 0;
      while (head < a.size() && head < b.size() && a[head] == b[head]) {
        out.emplace_back(aAt + head, bAt + head);
        ++head;
      }
      std::size_t tail = 0;
      while (tail < a.size() - head && tail < b.size() - head && a[a.size() - 1 - tail] == b[b.size() - 1 - tail]) {
        ++tail;
      }
      const Ids middleA = a.subspan(head, a.size() - head - tail);
      const Ids middleB = b.subspan(head, b.size() - head - tail);
      if (!middleA.empty() && !middleB.empty() && !exactPairs(middleA, middleB, aAt + head, bAt + head, out)) {
        std::size_t fromA = 0;
        std::size_t fromB = 0;
        const Pairs run = anchors(middleA, middleB);
        for (const auto& [i, j] : run) {
          matchPairs(
              middleA.subspan(fromA, i - fromA), middleB.subspan(fromB, j - fromB), aAt + head + fromA,
              bAt + head + fromB, out
          );
          out.emplace_back(aAt + head + i, bAt + head + j);
          fromA = i + 1;
          fromB = j + 1;
        }
        if (!run.empty()) {
          matchPairs(middleA.subspan(fromA), middleB.subspan(fromB), aAt + head + fromA, bAt + head + fromB, out);
        }
      }
      for (std::size_t i = tail; i > 0; --i) {
        out.emplace_back(aAt + a.size() - i, bAt + b.size() - i);
      }
    }

    class Interner {
    public:
      std::vector<int> ids(const std::vector<Text>& lines) {
        std::vector<int> out;
        out.reserve(lines.size());
        for (const Text& line : lines) {
          out.push_back(m_ids.try_emplace(line.content, static_cast<int>(m_ids.size())).first->second);
        }
        return out;
      }

    private:
      std::unordered_map<std::string_view, int> m_ids;
    };

    // One side of a merge against the base.
    struct Side {
      std::vector<Text> lines;
      std::vector<int> ids;
      std::vector<std::size_t> matched;            // base line -> line of this side, or kUnmatched
      std::vector<std::vector<std::size_t>> added; // added[g]: this side's new lines before base line g

      Side(std::string_view text, Ids baseIds, Interner& interner) : lines(split(text)), ids(interner.ids(lines)) {
        matched.assign(baseIds.size(), kUnmatched);
        added.resize(baseIds.size() + 1);
        Pairs pairs;
        matchPairs(baseIds, ids, 0, 0, pairs);
        std::size_t line = 0;
        std::size_t gap = 0;
        for (const auto& [base, own] : pairs) {
          for (; line < own; ++line) {
            added[gap].push_back(line);
          }
          matched[base] = own;
          line = own + 1;
          gap = base + 1;
        }
        for (; line < lines.size(); ++line) {
          added[gap].push_back(line);
        }
      }
    };

    std::string_view eolIn(const std::vector<Text>& lines) {
      for (const Text& line : lines) {
        if (!line.ending.empty()) {
          return line.ending;
        }
      }
      return {};
    }

    bool endsWithNewline(const std::vector<Text>& lines) { return !lines.empty() && !lines.back().ending.empty(); }

    std::string mergeLines(std::string_view base, std::string_view ours, std::string_view theirs) {
      if (ours == base || ours == theirs) {
        return std::string(theirs);
      }
      if (theirs == base) {
        return std::string(ours);
      }
      Interner interner;
      const std::vector<Text> baseLines = split(base);
      const std::vector<int> baseIds = interner.ids(baseLines);
      const Side mine(ours, baseIds, interner);
      const Side other(theirs, baseIds, interner);

      std::vector<Text> out;
      const auto kept = [&](std::size_t line) {
        return mine.matched[line] != kUnmatched && other.matched[line] != kUnmatched;
      };
      const auto take = [&](const Side& side, std::span<const std::size_t> lines) {
        for (const std::size_t line : lines) {
          out.push_back(side.lines[line]);
        }
      };

      std::size_t first = 0;
      while (first <= baseLines.size()) {
        // A chunk runs up to the next base line both sides kept.
        std::size_t last = first;
        while (last < baseLines.size() && !kept(last)) {
          ++last;
        }
        std::vector<int> theirsChange;
        std::vector<int> oursChange;
        for (std::size_t gap = first; gap <= last; ++gap) {
          for (const std::size_t line : other.added[gap]) {
            theirsChange.push_back(other.ids[line]);
          }
          for (const std::size_t line : mine.added[gap]) {
            oursChange.push_back(mine.ids[line]);
          }
        }
        // Which of our new lines of this chunk theirs brings already.
        std::vector<bool> shared(oursChange.size(), theirsChange == oursChange);
        Pairs pairs;
        matchPairs(theirsChange, oursChange, 0, 0, pairs);
        std::size_t position = 0;
        std::vector<std::string_view> oursText;
        for (std::size_t gap = first; gap <= last; ++gap) {
          for (const std::size_t line : mine.added[gap]) {
            oursText.push_back(mine.lines[line].content);
          }
        }
        for (const auto& [t, o] : pairs) {
          // A blank line separates blocks: two blocks keep their own unless it opens or closes both.
          const bool edge = (t == 0 && o == 0) || (t + 1 == theirsChange.size() && o + 1 == oursChange.size());
          if (edge || oursText[o].find_first_not_of(" \t") != std::string_view::npos) {
            shared[o] = true;
          }
        }
        for (std::size_t gap = first; gap <= last; ++gap) {
          const auto& t = other.added[gap];
          const auto& o = mine.added[gap];
          take(other, t);
          // Ours go after theirs, but before an ending the two have in common.
          std::size_t tail = 0;
          while (tail < t.size() && tail < o.size() && shared[position + o.size() - 1 - tail]
                 && other.ids[t[t.size() - 1 - tail]] == mine.ids[o[o.size() - 1 - tail]]) {
            ++tail;
          }
          std::vector<Text> fresh;
          for (std::size_t i = 0; i < o.size(); ++i) {
            if (!shared[position + i]) {
              // It takes the ending of the file it goes into.
              fresh.push_back({mine.lines[o[i]].content, {}});
            }
          }
          out.insert(out.end() - static_cast<std::ptrdiff_t>(tail), fresh.begin(), fresh.end());
          position += o.size();
        }
        if (last < baseLines.size()) {
          const Text& theirsLine = other.lines[other.matched[last]];
          const Text& oursLine = mine.lines[mine.matched[last]];
          out.push_back(theirsLine.ending != baseLines[last].ending ? theirsLine : oursLine);
        }
        first = last + 1;
      }

      std::string_view eol = eolIn(other.lines);
      if (eol.empty()) {
        eol = eolIn(mine.lines);
      }
      if (eol.empty()) {
        eol = "\n";
      }
      const bool baseNewline = endsWithNewline(baseLines);
      const bool newline = endsWithNewline(mine.lines) != baseNewline ? endsWithNewline(mine.lines)
                                                                        : endsWithNewline(other.lines);
      std::string text;
      for (std::size_t i = 0; i < out.size(); ++i) {
        text += out[i].content;
        if (i + 1 < out.size() || newline) {
          text += out[i].ending.empty() ? eol : out[i].ending;
        }
      }
      return text;
    }

    std::string_view bare(std::string_view text) {
      while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.remove_suffix(1);
      }
      return text;
    }

    const FieldLines* findField(const Sections& sections, std::string_view key) {
      const auto found = std::ranges::find(sections.fields, key, &FieldLines::key);
      return found == sections.fields.end() ? nullptr : &*found;
    }

    std::string_view block(std::string_view text, const Sections& sections) {
      return text.substr(0, text.size() - sections.body.size());
    }

    std::string mergeFrontMatter(
        const Sections& base, const Sections& ours, const Sections& theirs, std::string_view baseBlock,
        std::string_view oursBlock, std::string_view theirsBlock
    ) {
      if (oursBlock == baseBlock || oursBlock == theirsBlock) {
        return std::string(theirsBlock);
      }
      if (theirsBlock == baseBlock) {
        return std::string(oursBlock);
      }
      std::vector<std::string_view> keys;
      for (const Sections* side : {&theirs, &ours}) {
        for (const FieldLines& field : side->fields) {
          if (!std::ranges::contains(keys, field.key)) {
            keys.push_back(field.key);
          }
        }
      }
      std::string_view eol = "\n";
      for (const std::string_view open : {theirs.open, ours.open}) {
        if (!open.empty()) {
          eol = open.ends_with("\r\n") ? "\r\n" : "\n";
          break;
        }
      }
      std::string fields;
      const auto put = [&](const FieldLines* field) {
        if (field != nullptr) {
          fields += bare(field->text);
          fields += eol;
        }
      };
      const auto value = [](const FieldLines* field) { return field == nullptr ? std::string_view() : bare(field->text); };
      for (const std::string_view key : keys) {
        const FieldLines* b = findField(base, key);
        const FieldLines* o = findField(ours, key);
        const FieldLines* t = findField(theirs, key);
        if (value(o) == value(b)) {
          put(t);
        } else if (value(t) == value(b) || value(o) == value(t)) {
          put(o);
        } else if (key == "id") {
          // Whatever points at the note knows the id already on disk.
          put(t != nullptr ? t : o);
        } else if (key == "created" || key == "desktop" || key == "deleted") {
          put(o != nullptr ? o : t);
        } else {
          put(t);
          put(o);
        }
      }
      std::string out{theirs.bom.empty() ? ours.bom : theirs.bom};
      if (fields.find_first_not_of(" \t\r\n") != std::string::npos) {
        out += theirs.open.empty() ? ours.open : theirs.open;
        out += fields;
        out += theirs.close.empty() ? ours.close : theirs.close;
      }
      return out;
    }

    // Each line with its ending, as one.
    std::vector<Text> wholeLines(std::string_view text) {
      std::vector<Text> lines = split(text);
      for (Text& line : lines) {
        line = {{line.content.data(), line.content.size() + line.ending.size()}, {}};
      }
      return lines;
    }

    bool continuation(std::string_view text, std::size_t at) {
      return at < text.size() && (static_cast<unsigned char>(text[at]) & 0xC0U) == 0x80U;
    }

    // The bytes two texts share at their start and, behind that, at their end, both in whole characters.
    std::pair<std::size_t, std::size_t> sharedEnds(std::string_view one, std::string_view other) {
      const std::size_t common = std::min(one.size(), other.size());
      std::size_t head = 0;
      while (head < common && one[head] == other[head]) {
        ++head;
      }
      while (head > 0 && (continuation(one, head) || continuation(other, head))) {
        --head;
      }
      std::size_t tail = 0;
      while (tail < common - head && one[one.size() - 1 - tail] == other[other.size() - 1 - tail]) {
        ++tail;
      }
      while (tail > 0 && continuation(one, one.size() - tail)) {
        --tail;
      }
      return {head, tail};
    }

    // Adds what differs between `old`, which starts at `at` of the old text, and `now`.
    void differ(std::size_t at, std::string_view old, std::string_view now, std::vector<Difference>& out) {
      const auto [head, tail] = sharedEnds(old, now);
      const std::string_view gone = old.substr(head, old.size() - head - tail);
      const std::string_view come = now.substr(head, now.size() - head - tail);
      if (gone.empty() && come.empty()) {
        return;
      }
      const std::size_t start = at + head;
      // Two places that touch in both texts are one.
      if (!out.empty() && out.back().end == start && out.back().text.data() + out.back().text.size() == come.data()) {
        out.back().end += gone.size();
        out.back().text = {out.back().text.data(), out.back().text.size() + come.size()};
        return;
      }
      out.push_back({start, start + gone.size(), come});
    }

  } // namespace

  std::vector<Difference> differences(std::string_view before, std::string_view after) {
    Interner interner;
    const std::vector<Text> old = wholeLines(before);
    const std::vector<Text> now = wholeLines(after);
    const std::vector<int> oldIds = interner.ids(old);
    const std::vector<int> nowIds = interner.ids(now);
    Pairs pairs;
    matchPairs(oldIds, nowIds, 0, 0, pairs);
    pairs.emplace_back(old.size(), now.size());

    const auto offset = [](std::string_view text, const std::vector<Text>& lines, std::size_t line) {
      return line < lines.size() ? static_cast<std::size_t>(lines[line].content.data() - text.data()) : text.size();
    };
    std::vector<Difference> out;
    // The old lines [from, to) became the new lines [first, last).
    const auto place = [&](std::size_t from, std::size_t to, std::size_t first, std::size_t last) {
      const std::size_t at = offset(before, old, from);
      const std::size_t begin = offset(after, now, first);
      differ(
          at, before.substr(at, offset(before, old, to) - at), after.substr(begin, offset(after, now, last) - begin), out
      );
    };
    std::size_t line = 0;
    std::size_t other = 0;
    for (const auto& [oldMatch, nowMatch] : pairs) {
      // Lines that changed pair off one by one, so that each is its own place. With more on one side, they pair from
      // the end of the run that keeps more bytes, and the rest came or went as whole lines.
      const std::size_t count = std::min(oldMatch - line, nowMatch - other);
      const auto kept = [&](std::size_t from, std::size_t first) {
        std::size_t bytes = 0;
        for (std::size_t i = 0; i < count; ++i) {
          const auto [head, tail] = sharedEnds(old[from + i].content, now[first + i].content);
          bytes += head + tail;
        }
        return bytes;
      };
      const bool front = kept(line, other) >= kept(oldMatch - count, nowMatch - count);
      if (!front) {
        place(line, oldMatch - count, other, nowMatch - count);
      }
      for (std::size_t i = 0; i < count; ++i) {
        const std::size_t from = front ? line + i : oldMatch - count + i;
        const std::size_t first = front ? other + i : nowMatch - count + i;
        place(from, from + 1, first, first + 1);
      }
      if (front) {
        place(line + count, oldMatch, other + count, nowMatch);
      }
      line = oldMatch + 1;
      other = nowMatch + 1;
    }
    return out;
  }

  std::string merge(std::string_view base, std::string_view ours, std::string_view theirs) {
    if (ours == base || ours == theirs) {
      return std::string(theirs);
    }
    if (theirs == base) {
      return std::string(ours);
    }
    const Sections b = splitSections(base);
    const Sections o = splitSections(ours);
    const Sections t = splitSections(theirs);
    return mergeFrontMatter(b, o, t, block(base, b), block(ours, o), block(theirs, t))
        + mergeLines(b.body, o.body, t.body);
  }

  std::string combine(std::string_view ours, std::string_view theirs) {
    const Sections o = splitSections(ours);
    const Sections t = splitSections(theirs);
    Interner interner;
    const std::vector<Text> theirsLines = split(t.body);
    const std::vector<Text> oursLines = split(o.body);
    const std::vector<int> theirsIds = interner.ids(theirsLines);
    const std::vector<int> oursIds = interner.ids(oursLines);
    Pairs pairs;
    matchPairs(theirsIds, oursIds, 0, 0, pairs);
    std::string shared;
    for (const auto& [line, match] : pairs) {
      shared += theirsLines[line].content;
      shared += '\n';
    }
    return mergeFrontMatter(Sections{}, o, t, {}, block(ours, o), block(theirs, t))
        + mergeLines(shared, o.body, t.body);
  }

} // namespace desk::notes
