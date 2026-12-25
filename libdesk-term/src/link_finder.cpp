#include "link_finder.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <string_view>
#include <utility>

namespace term {

  namespace {

    bool separator(char32_t c) {
      return c == ' ' || c == '\t' || (c != 0 && c < 0x20) || std::u32string_view(U"\"'`<>()[]{}|").contains(c);
    }

    bool trailing(char32_t c) { return std::u32string_view(U".,;:!?").contains(c); }

    bool blank(char32_t c) { return c == ' ' || c == '\t'; }

    bool schemeChar(char32_t c) {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' || c == '-'
             || c == '.';
    }

    std::string utf8(std::u32string_view cells) {
      std::string out;
      for (const char32_t c : cells) {
        if (c == 0) {
          continue;
        }
        if (c < 0x80) {
          out += static_cast<char>(c);
        } else if (c < 0x800) {
          out += static_cast<char>(0xC0 | (c >> 6));
          out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
          out += static_cast<char>(0xE0 | (c >> 12));
          out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
          out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
          out += static_cast<char>(0xF0 | (c >> 18));
          out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
          out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
          out += static_cast<char>(0x80 | (c & 0x3F));
        }
      }
      return out;
    }

    // Consumes digits at the front of s; false when there are none.
    bool digits(std::string_view& s) {
      const std::size_t n = std::min(s.find_first_not_of("0123456789"), s.size());
      s.remove_prefix(n);
      return n > 0;
    }

    // One position after a ':' or '#': "12", "L12", "12-40", "L12-L40", "L12C3", as editors and agents print them.
    bool position(std::string_view s) {
      for (int part = 0; part < 2; ++part) {
        if (s.starts_with('L')) {
          s.remove_prefix(1);
        }
        if (!digits(s)) {
          return false;
        }
        if (s.starts_with('C')) {
          s.remove_prefix(1);
          if (!digits(s)) {
            return false;
          }
        }
        if (part == 0 && s.starts_with('-')) {
          s.remove_prefix(1);
          continue;
        }
        break;
      }
      return s.empty();
    }

    // Drops a "#L..." fragment and up to two ":<position>" suffixes (line, column).
    std::string_view withoutPosition(std::string_view s) {
      if (const std::size_t hash = s.rfind('#'); hash != std::string_view::npos && s.substr(hash + 1).starts_with('L')
                                                 && position(s.substr(hash + 1))) {
        s = s.substr(0, hash);
      }
      for (int i = 0; i < 2; ++i) {
        const std::size_t colon = s.rfind(':');
        if (colon == std::string_view::npos || !position(s.substr(colon + 1))) {
          break;
        }
        s = s.substr(0, colon);
      }
      return s;
    }

    // The file:// URI of an existing path written as text, else nothing.
    std::optional<std::string> pathUri(std::string_view token, const std::string& cwd) {
      const std::string_view text = withoutPosition(token);
      std::filesystem::path path;
      if (text.starts_with('/')) {
        path = text;
      } else if (text.starts_with("~/")) {
        const char* home = std::getenv("HOME");
        if (home == nullptr) {
          return std::nullopt;
        }
        path = std::filesystem::path(home) / text.substr(2);
      } else if (!cwd.empty() && !text.empty()) {
        path = std::filesystem::path(cwd) / text;
      } else {
        return std::nullopt;
      }
      std::error_code ec;
      if (!std::filesystem::exists(path, ec)) {
        return std::nullopt;
      }
      return fileUri(path.lexically_normal().string());
    }

    // The rows of one line: a row the terminal wrapped continues on the next.
    struct Line {
      std::u32string cells;
      std::vector<std::pair<int, int>> at; // (row, column) of each cell
      [[nodiscard]] int size() const { return static_cast<int>(cells.size()); }
      [[nodiscard]] int textStart() const {
        int i = 0;
        while (i < size() && blank(cells[static_cast<std::size_t>(i)])) {
          ++i;
        }
        return i;
      }
      [[nodiscard]] int textEnd() const {
        int i = size();
        while (i > 0 && blank(cells[static_cast<std::size_t>(i - 1)])) {
          --i;
        }
        return i;
      }
      // A program that wraps its own output fills a line to its wrap width, a few columns short of the terminal's.
      [[nodiscard]] bool full() const { return textEnd() >= size() - 6; }
    };

    // A word of a line: cells [start, end) between separators.
    struct Word {
      int line = 0;
      int start = 0;
      int end = 0;
    };

    std::optional<Word> wordAt(const std::vector<Line>& lines, int line, int i) {
      const std::u32string& cells = lines[static_cast<std::size_t>(line)].cells;
      const int n = static_cast<int>(cells.size());
      while (i > 0 && i < n && cells[static_cast<std::size_t>(i)] == 0) {
        --i;
      }
      if (i < 0 || i >= n || separator(cells[static_cast<std::size_t>(i)])) {
        return std::nullopt;
      }
      Word word{.line = line, .start = i, .end = i + 1};
      while (word.start > 0 && !separator(cells[static_cast<std::size_t>(word.start - 1)])) {
        --word.start;
      }
      while (word.end < n && !separator(cells[static_cast<std::size_t>(word.end)])) {
        ++word.end;
      }
      return word;
    }

    // The rows as the lines the terminal wrapped them from.
    std::vector<Line> linesOf(std::span<const LinkRow> rows) {
      std::vector<Line> lines;
      for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
        if (r == 0 || !rows[static_cast<std::size_t>(r - 1)].wraps) {
          lines.emplace_back();
        }
        Line& line = lines.back();
        const std::span<const char32_t> cells = rows[static_cast<std::size_t>(r)].cells;
        for (int c = 0; c < static_cast<int>(cells.size()); ++c) {
          line.cells += cells[static_cast<std::size_t>(c)];
          line.at.emplace_back(r, c);
        }
      }
      return lines;
    }

    // A path a program broke over its own lines spans at most this many words.
    constexpr std::size_t kMaxWords = 4;

    void addSpans(const Line& line, int start, int end, std::vector<RowSpan>& spans) {
      for (int i = start; i < end; ++i) {
        const auto [row, col] = line.at[static_cast<std::size_t>(i)];
        if (!spans.empty() && spans.back().row == row && spans.back().end == col) {
          ++spans.back().end;
        } else {
          spans.push_back({.row = row, .start = col, .end = col + 1});
        }
      }
    }

  } // namespace

  std::string fileUri(const std::string& path) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = "file://";
    for (const char ch : path) {
      const auto c = static_cast<unsigned char>(ch);
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
          || std::string_view("/-._~").contains(ch)) {
        out += ch;
      } else {
        out += '%';
        out += kHex[c >> 4];
        out += kHex[c & 0xF];
      }
    }
    return out;
  }

  namespace {

  std::optional<RowLink> findIn(const std::vector<Line>& lines, int hoveredLine, int hoveredCell, const std::string& cwd) {
    const Line& line = lines[static_cast<std::size_t>(hoveredLine)];
    while (hoveredCell > 0 && line.cells[static_cast<std::size_t>(hoveredCell)] == 0) {
      --hoveredCell;
    }
    const std::optional<Word> hovered = wordAt(lines, hoveredLine, hoveredCell);
    if (!hovered) {
      return std::nullopt;
    }
    // The words a program may have broken one link into: the hovered word, the words before it that end full lines,
    // and the words after it that start the lines after full ones.
    std::vector<Word> words{*hovered};
    std::size_t hoveredWord = 0;
    for (std::size_t added = 0; added + 1 < kMaxWords; ++added) {
      const Word& last = words.back();
      const Line& lastLine = lines[static_cast<std::size_t>(last.line)];
      const int next = last.line + 1;
      if (last.end != lastLine.textEnd() || !lastLine.full() || next >= static_cast<int>(lines.size())) {
        break;
      }
      const std::optional<Word> word = wordAt(lines, next, lines[static_cast<std::size_t>(next)].textStart());
      if (!word || word->start != lines[static_cast<std::size_t>(next)].textStart()) {
        break;
      }
      words.push_back(*word);
    }
    for (std::size_t added = 0; added + 1 < kMaxWords; ++added) {
      const Word& first = words.front();
      const int previous = first.line - 1;
      if (first.start != lines[static_cast<std::size_t>(first.line)].textStart() || previous < 0
          || !lines[static_cast<std::size_t>(previous)].full()) {
        break;
      }
      const int lastCell = lines[static_cast<std::size_t>(previous)].textEnd() - 1;
      const std::optional<Word> word = wordAt(lines, previous, lastCell);
      if (!word || word->end != lastCell + 1) {
        break;
      }
      words.insert(words.begin(), *word);
      ++hoveredWord;
    }
    const auto trimmedEnd = [&](const Word& word) {
      const std::u32string& cells = lines[static_cast<std::size_t>(word.line)].cells;
      int end = word.end;
      while (end > word.start && trailing(cells[static_cast<std::size_t>(end - 1)])) {
        --end;
      }
      return end;
    };

    // A URL starts at its scheme in the hovered word or in a word before it, and runs through the last word: no file
    // tells where a broken URL ends. A word with "://" in it is never a path.
    for (std::size_t w = hoveredWord + 1; w-- > 0;) {
      const Word& head = words[w];
      const std::u32string_view text = std::u32string_view(lines[static_cast<std::size_t>(head.line)].cells)
                                           .substr(static_cast<std::size_t>(head.start),
                                                   static_cast<std::size_t>(head.end - head.start));
      const std::size_t k = text.find(U"://");
      if (k == std::u32string_view::npos) {
        continue;
      }
      std::size_t p = k;
      while (p > 0 && schemeChar(text[p - 1])) {
        --p;
      }
      std::string scheme = utf8(text.substr(p, k - p));
      for (char& c : scheme) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      }
      const int from = head.start + static_cast<int>(p);
      const std::size_t last = words.size() - 1;
      const int to = trimmedEnd(words[last]);
      const bool valid = scheme == "http" || scheme == "https" || scheme == "file";
      if (!valid && w < hoveredWord) {
        break;
      }
      if (!valid || (w == hoveredWord && hoveredCell < from) || (last == hoveredWord && hoveredCell >= to)
          || (w == last && head.start + static_cast<int>(k) + 3 >= to)) {
        return std::nullopt;
      }
      RowLink link;
      for (std::size_t i = w; i <= last; ++i) {
        const Word& word = words[i];
        const int start = i == w ? from : word.start;
        const int end = i == last ? to : word.end;
        link.uri += utf8(std::u32string_view(lines[static_cast<std::size_t>(word.line)].cells)
                             .substr(static_cast<std::size_t>(start), static_cast<std::size_t>(end - start)));
        addSpans(lines[static_cast<std::size_t>(word.line)], start, end, link.spans);
      }
      return link;
    }

    // The longest run of words around the hovered one that names an existing path; trailing punctuation ends a run.
    for (std::size_t count = std::min(words.size(), kMaxWords); count > 0; --count) {
      for (std::size_t first = hoveredWord + 1 >= count ? hoveredWord + 1 - count : 0;
           first <= hoveredWord && first + count <= words.size(); ++first) {
        const std::size_t last = first + count - 1;
        const Word& tail = words[last];
        const Line& tailLine = lines[static_cast<std::size_t>(tail.line)];
        int tailEnd = tail.end;
        while (tailEnd > tail.start && trailing(tailLine.cells[static_cast<std::size_t>(tailEnd - 1)])) {
          --tailEnd;
        }
        if (last == hoveredWord && hoveredCell >= tailEnd) {
          continue;
        }
        std::u32string text;
        for (std::size_t w = first; w <= last; ++w) {
          const Word& word = words[w];
          const int wordEnd = w == last ? tailEnd : word.end;
          text += std::u32string_view(lines[static_cast<std::size_t>(word.line)].cells)
                      .substr(static_cast<std::size_t>(word.start), static_cast<std::size_t>(wordEnd - word.start));
        }
        std::optional<std::string> uri = pathUri(utf8(text), cwd);
        if (!uri) {
          continue;
        }
        RowLink link{.uri = std::move(*uri)};
        for (std::size_t w = first; w <= last; ++w) {
          const Word& word = words[w];
          addSpans(lines[static_cast<std::size_t>(word.line)], word.start, w == last ? tailEnd : word.end, link.spans);
        }
        return link;
      }
    }
    return std::nullopt;
  }

  } // namespace

  std::optional<RowLink> findLink(std::span<const LinkRow> rows, int row, int col, const std::string& cwd) {
    if (row < 0 || row >= static_cast<int>(rows.size()) || col < 0
        || col >= static_cast<int>(rows[static_cast<std::size_t>(row)].cells.size())) {
      return std::nullopt;
    }
    const std::vector<Line> lines = linesOf(rows);
    for (std::size_t line = 0; line < lines.size(); ++line) {
      if (const auto at = std::ranges::find(lines[line].at, std::pair(row, col)); at != lines[line].at.end()) {
        return findIn(lines, static_cast<int>(line), static_cast<int>(at - lines[line].at.begin()), cwd);
      }
    }
    return std::nullopt;
  }

  std::vector<RowLink> findLinks(std::span<const LinkRow> rows, const std::string& cwd) {
    const int count = static_cast<int>(rows.size());
    // Every prompt of a shell prints the folder it is in: a letter there would only crowd the others.
    const std::optional<std::string> own = pathUri(cwd, cwd);
    const auto here = [&](std::string_view uri) { return own && (uri == *own || uri == *own + "/"); };
    std::vector<RowLink> links;
    const auto covered = [&](int row, int col) {
      for (const RowLink& link : links) {
        for (const RowSpan& span : link.spans) {
          if (span.row == row && col >= span.start && col < span.end) {
            return span.end;
          }
        }
      }
      return -1;
    };
    // The lines are put together once: a long wrapped one again for each of its words would hold the window up.
    const std::vector<Line> lines = linesOf(rows);
    int line = -1;  // the one this row is part of
    int offset = 0; // its cells before this row
    for (int row = 0; row < count; ++row) {
      if (row > 0 && rows[static_cast<std::size_t>(row - 1)].wraps) {
        offset += static_cast<int>(rows[static_cast<std::size_t>(row - 1)].cells.size());
      } else {
        ++line;
        offset = 0;
      }
      const std::span<const char32_t> cells = rows[static_cast<std::size_t>(row)].cells;
      const int columns = static_cast<int>(cells.size());
      for (int col = 0; col < columns;) {
        if (separator(cells[static_cast<std::size_t>(col)])) {
          ++col;
          continue;
        }
        int end = col + 1;
        while (end < columns && !separator(cells[static_cast<std::size_t>(end)])) {
          ++end;
        }
        if (const int after = covered(row, col); after >= 0) {
          col = after;
          continue;
        }
        const std::u32string_view word(cells.data() + col, static_cast<std::size_t>(end - col));
        // Before a URL inside a word ("url=https://...") the word is no link yet.
        const std::size_t slashes = word.find(U"://");
        const bool url = slashes != std::u32string_view::npos;
        std::optional<RowLink> link = findIn(lines, line, offset + col, cwd);
        if (!link) {
          std::size_t scheme = url ? slashes : 0;
          while (scheme > 0 && schemeChar(word[scheme - 1])) {
            --scheme;
          }
          col = scheme > 0 ? col + static_cast<int>(scheme) : end;
          continue;
        }
        const RowSpan& last = link->spans.back();
        const bool named = url || link->spans.size() > 1 || word.contains(U'/') || word.contains(U':') || word.contains(U'#');
        const bool letters = std::ranges::any_of(word, [](char32_t c) { return c > 0x7F || std::isalnum(static_cast<int>(c)) != 0; });
        const int next = last.row == row ? last.end : end;
        if (named && letters && !here(link->uri)) {
          links.push_back(std::move(*link));
        }
        col = std::max(col + 1, next);
      }
    }
    return links;
  }

  std::string linkHint(std::string_view uri, std::string_view path, std::u32string_view text) {
    std::string shown = utf8(text);
    std::ranges::transform(shown, shown.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    while (!shown.empty() && blank(static_cast<unsigned char>(shown.back()))) {
      shown.pop_back();
    }
    shown.erase(0, std::min(shown.find_first_not_of(" \t"), shown.size()));
    if (!path.empty()) {
      const std::string name = std::filesystem::path(path.ends_with('/') ? path.substr(0, path.size() - 1) : path).filename().string();
      return utf8(text).contains(name) ? std::string() : name;
    }
    // The part of an address that says whose it is.
    const auto host = [](std::string_view address) {
      if (const std::size_t scheme = address.find("://"); scheme != std::string_view::npos) {
        address.remove_prefix(scheme + 3);
      }
      address = address.substr(0, address.find_first_of("/?#\\"));
      if (const std::size_t user = address.rfind('@'); user != std::string_view::npos) {
        address.remove_prefix(user + 1); // "bank.example@other.example" is at other.example
      }
      std::string out(address);
      std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return out;
    };
    if (uri.starts_with("mailto:")) {
      const std::string to(uri.substr(7, uri.find('?') == std::string_view::npos ? uri.npos : uri.find('?') - 7));
      std::string lower(to);
      std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return shown.contains(lower) ? std::string() : to;
    }
    const std::string real = host(uri);
    return host(shown) == real ? std::string() : real;
  }

  std::vector<std::string> linkLetters(std::size_t count) {
    static constexpr std::string_view kLetters = "ASDFGHJKLQWERTYUIOPZXCVBNM";
    std::vector<std::string> out;
    const bool pairs = count > kLetters.size();
    count = std::min(count, kLetters.size() * kLetters.size());
    for (std::size_t i = 0; i < count; ++i) {
      std::string& name = out.emplace_back();
      if (pairs) {
        name += kLetters[i / kLetters.size()];
      }
      name += kLetters[i % kLetters.size()];
    }
    return out;
  }

} // namespace term
