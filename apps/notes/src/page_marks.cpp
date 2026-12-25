#include "page_marks.h"

#include "core/files/directory_scanner.h"
#include "protocols/uri.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <glib.h>
#include <iterator>
#include <limits>
#include <utility>

namespace notes::marks {

  namespace {

    bool space(char c) { return c == ' ' || c == '\t'; }
    bool alnum(char c) { return g_ascii_isalnum(c) != 0; }
    bool list(const Line& line) { return line.kind == LineKind::Check || line.kind == LineKind::Bullet; }
    bool title(const Line& line) { return line.kind == LineKind::Heading && line.level == 1; }
    bool section(const Line& line) { return line.kind == LineKind::Heading && line.level > 1; }

    std::string_view slice(std::string_view text, std::size_t first, std::size_t last) {
      return text.substr(first, last - first);
    }

    std::size_t indentOf(std::string_view content) {
      std::size_t at = 0;
      while (at < content.size() && space(content[at])) {
        ++at;
      }
      return at;
    }

    std::string_view fenceOf(std::string_view content) {
      content.remove_prefix(indentOf(content));
      if (content.starts_with("```")) {
        return "```";
      }
      return content.starts_with("~~~") ? std::string_view("~~~") : std::string_view();
    }

    // Whether text starts as something of its own, so that a new note puts no title mark before it. A single
    // character is one the user typed, maybe the start of a mark.
    bool ownStart(std::string_view text) {
      constexpr std::string_view blanks = " \t\r\n";
      if (blanks.contains(text.front())) {
        return true;
      }
      if (text.size() == 1) {
        return std::string_view("#-*+>`~![").contains(text.front());
      }
      for (const std::string_view mark : {"- ", "* ", "+ ", ">", "```", "~~~", "!["}) {
        if (text.starts_with(mark)) {
          return true;
        }
      }
      if (const auto hashes = std::min(text.find_first_not_of('#'), text.size()); hashes > 0) {
        return hashes == text.size() || blanks.contains(text[hashes]);
      }
      const auto digits = text.find_first_not_of("0123456789");
      return digits != 0
          && digits != std::string_view::npos
          && (text.substr(digits).starts_with(". ") || text.substr(digits).starts_with(") "));
    }

    std::string written(const When& when) {
      std::string out = std::format(
          "@{:04}-{:02}-{:02}", static_cast<int>(when.date.year()), static_cast<unsigned>(when.date.month()),
          static_cast<unsigned>(when.date.day())
      );
      if (when.time) {
        const auto minutes = when.time->count();
        out += std::format(" {:02}:{:02}", minutes / 60, minutes % 60);
      }
      return out;
    }

    // Where `time` stands as a time of its own in `content`, from `from` on.
    std::size_t findTime(std::string_view content, std::string_view time, std::size_t from) {
      for (auto at = content.find(time, from); at != std::string_view::npos; at = content.find(time, at + 1)) {
        const auto after = at + time.size();
        if ((at == 0 || space(content[at - 1]) || content[at - 1] == '(') && (after >= content.size() || !alnum(content[after]))) {
          return at;
        }
      }
      return std::string_view::npos;
    }

    // The targets of a line that is nothing but local pictures.
    std::vector<Range> picturesOf(std::string_view content, const std::vector<Link>& found) {
      std::vector<Range> targets;
      auto at = indentOf(content);
      for (const Link& link : found) {
        if (link.whole.begin < at) {
          continue; // inside the picture before
        }
        if (link.kind != Link::Kind::Picture || link.whole.begin != at
            || !desk::notes::targetPath(slice(content, link.target.begin, link.target.end))) {
          return {};
        }
        targets.push_back(link.target);
        at = link.whole.end;
        while (at < content.size() && space(content[at])) {
          ++at;
        }
      }
      return at == content.size() ? targets : std::vector<Range>();
    }

    // The bytes a link does not show.
    std::array<Range, 2> hidden(const Link& link) {
      return {Range{link.whole.begin, link.words.begin}, Range{link.words.end, link.whole.end}};
    }

    bool overlaps(const Range& one, const Range& other) { return one.begin < other.end && other.begin < one.end; }

    // The links drawn as links, in offsets of `content`: bare addresses and words whose target a click opens.
    std::vector<Link> shownLinks(std::string_view content, const std::vector<Link>& found, std::size_t words, const Opens& opens) {
      std::vector<Link> out;
      std::size_t end = words;
      for (const Link& link : found) {
        if (link.whole.begin < end) {
          continue;
        }
        const auto target = slice(content, link.target.begin, link.target.end);
        const bool web = desk::notes::webAddress(target);
        if (link.kind == Link::Kind::Address || (link.kind == Link::Kind::Definition && web)) {
          out.push_back({Link::Kind::Address, link.target, link.target, link.target});
        } else if (link.kind == Link::Kind::Words && link.words.begin < link.words.end && (web || (opens && opens(target)))) {
          out.push_back(link);
        } else {
          continue;
        }
        end = link.whole.end;
      }
      return out;
    }

    void mark(Line& line, std::string_view content, const desk::notes::Line& source, const Opens& opens) {
      const auto base = line.first;
      const auto indent = indentOf(content);
      line.blank = indent == content.size();
      line.words = base;
      line.shownEnd = line.end;
      if (line.code) {
        return;
      }
      std::size_t words = 0;
      const std::vector<Link> found = desk::notes::links(content);
      if (line.kind == LineKind::Heading) {
        const auto hashes = std::min(content.find_first_not_of('#'), content.size());
        line.level = static_cast<int>(hashes);
        words = std::min(content.size(), hashes + 1);
      } else if (list(line)) {
        words = std::min(content.size(), indent + (line.kind == LineKind::Check ? 6 : 2));
        const auto columns = static_cast<int>(indent + std::ranges::count(content.substr(0, indent), '\t'));
        line.level = columns / 2;
      } else if (auto pictures = picturesOf(content, found); !pictures.empty()) {
        for (const Range& target : pictures) {
          line.pictures.push_back({base + target.begin, base + target.end});
        }
        return;
      }
      line.words = base + words;
      const std::vector<Link> drawn = shownLinks(content, found, words, opens);
      const auto conceals = [&](const Range& range) {
        return std::ranges::any_of(drawn, [&](const Link& link) {
          return std::ranges::any_of(hidden(link), [&](const Range& mark) { return overlaps(mark, range); });
        });
      };

      std::size_t shown = content.size();
      if (source.key) {
        auto end = content.size();
        while (end > 0 && space(content[end - 1])) {
          --end;
        }
        auto begin = std::max(words, end - std::string_view("#key").size());
        while (begin > words && space(content[begin - 1])) {
          --begin;
        }
        line.keyMark = Range{base + begin, line.end};
        shown = begin;
      }
      if (source.when) {
        const auto time = written(*source.when);
        const auto at = findTime(content, time, words);
        if (at != std::string_view::npos && at + time.size() <= shown && !conceals({at, at + time.size()})) {
          const auto after = at + time.size();
          line.when = source.when;
          if (std::ranges::all_of(slice(content, after, shown), space)) {
            auto begin = at;
            while (begin > words && space(content[begin - 1])) {
              --begin;
            }
            line.whenMark = Range{base + begin, base + shown};
            shown = begin;
          } else {
            line.whenMark = Range{base + at, base + after};
          }
        }
      }
      line.shownEnd = base + shown;
      for (const Range& highlight : source.highlights) {
        if (highlight.begin >= words + 2 && highlight.end + 2 <= shown && !conceals({highlight.begin - 2, highlight.begin})
            && !conceals({highlight.end, highlight.end + 2})) {
          line.highlights.push_back({base + highlight.begin, base + highlight.end});
        }
      }
      for (const Link& link : drawn) {
        const auto moved = [base](const Range& range) { return Range{base + range.begin, base + range.end}; };
        line.links.push_back({link.kind, moved(link.whole), moved(link.words), moved(link.target)});
      }
    }

    std::string_view eolOf(std::string_view page) { return page.find("\r\n") != std::string_view::npos ? "\r\n" : "\n"; }

    // The mark that starts the next line of the same list.
    std::string prefixOf(std::string_view page, const Line& line) {
      const auto content = slice(page, line.first, line.end);
      const auto indent = indentOf(content);
      std::string out(content.substr(0, indent + 1));
      out += line.kind == LineKind::Check ? " [ ] " : " ";
      return out;
    }

    Edit insert(std::size_t at, std::string text, std::size_t caret) { return {at, at, std::move(text), caret, caret}; }
    Edit move(std::size_t caret) { return {caret, caret, {}, caret, caret}; }

    bool tail(const Line& line) {
      return line.keyMark.has_value() || (line.whenMark && line.whenMark->begin >= line.shownEnd);
    }

    std::string_view timeTail(std::string_view page, const Line& line) {
      return line.whenMark && line.whenMark->begin >= line.shownEnd ? slice(page, line.whenMark->begin, line.whenMark->end)
                                                                    : std::string_view();
    }

    // Where a line's time stands: from its `@` to behind its last digit.
    std::optional<Range> timeOf(std::string_view page, const Line& line) {
      if (line.code || !line.whenMark) {
        return std::nullopt;
      }
      const std::size_t begin = page.find('@', line.whenMark->begin);
      return Range{begin, begin + written(*line.when).size()};
    }

    // The words of `after` move up to the end of `before`'s; both lines' trailing marks stay at the end.
    Edit join(std::string_view page, const Line& before, const Line& after) {
      std::string text(slice(page, before.first, before.shownEnd));
      const auto part = [&text] {
        if (!text.empty() && !space(text.back())) {
          text += ' ';
        }
      };
      if (after.whenMark && after.whenMark->begin == after.words && after.words < after.shownEnd) {
        part();
      }
      text += slice(page, after.words, after.shownEnd);
      for (const Line* line : {&before, &after}) {
        const std::string_view time = timeTail(page, *line);
        if (time.starts_with('@')) {
          part();
        }
        text += time;
      }
      if (before.keyMark || after.keyMark) {
        text += " #key";
      }
      return {before.first, after.end, std::move(text), before.shownEnd, before.shownEnd};
    }

    // A pair of marks around words: a highlight's `==`, or a link's.
    struct Wrapped {
      Range whole;
      Range words;
    };

    std::vector<Wrapped> wrapped(const Line& line) {
      std::vector<Wrapped> out;
      for (const Range& highlight : line.highlights) {
        out.push_back({{highlight.begin - 2, highlight.end + 2}, highlight});
      }
      for (const Link& link : line.links) {
        if (link.kind == Link::Kind::Words) {
          out.push_back({link.whole, link.words});
        }
      }
      return out;
    }

    // `at` moved over the marks that start there (`forward`), or that end there.
    std::size_t pastMarks(const std::vector<Wrapped>& pairs, std::size_t at, bool forward) {
      for (bool moved = true; moved;) {
        moved = false;
        for (const Wrapped& pair : pairs) {
          for (const Range& mark : {Range{pair.whole.begin, pair.words.begin}, Range{pair.words.end, pair.whole.end}}) {
            if (mark.begin < mark.end && (forward ? mark.begin : mark.end) == at) {
              at = forward ? mark.end : mark.begin;
              moved = true;
            }
          }
        }
      }
      return at;
    }

    // Removing the only character between a pair of marks takes the marks with it.
    std::optional<Edit> emptied(std::string_view page, const Line& line, std::size_t first) {
      const std::vector<Wrapped> pairs = wrapped(line);
      Range gone{first, static_cast<std::size_t>(g_utf8_next_char(page.data() + first) - page.data())};
      bool grown = false;
      for (bool moved = true; moved;) {
        moved = false;
        for (const Wrapped& pair : pairs) {
          if (pair.words == gone) {
            gone = pair.whole;
            grown = moved = true;
          }
        }
      }
      if (!grown) {
        return std::nullopt;
      }
      return Edit{gone.begin, gone.end, {}, gone.begin, gone.begin};
    }

    // `edit` of one line's text as the note owner makes it.
    template <typename Change>
    std::optional<Edit> byNote(std::string_view page, const Line& line, Cursor at, Change change) {
      // Endings on both sides, so that an empty line is a line too.
      auto note = desk::notes::Note::parse("\n" + std::string(slice(page, line.first, line.end)) + "\n");
      if (!change(note)) {
        return std::nullopt;
      }
      std::string text = note.text().substr(1, note.text().size() - 2);
      const auto length = line.first + text.size();
      const auto map = [&](std::size_t offset) {
        if (offset <= line.shownEnd) {
          return std::min(offset, offset > line.first ? length : offset);
        }
        return offset <= line.end ? std::min(offset, length) : offset - line.end + length;
      };
      return Edit{line.first, line.end, std::move(text), map(at.anchor), map(at.caret)};
    }

  } // namespace

  std::string_view fenceAfter(std::string_view lines, std::string_view fence) {
    for (std::size_t at = 0; at < lines.size();) {
      const auto newline = lines.find('\n', at);
      const auto end = newline == std::string_view::npos ? lines.size() : newline;
      const auto mark = fenceOf(slice(lines, at, end));
      if (fence.empty()) {
        fence = mark;
      } else if (mark == fence) {
        fence = {};
      }
      at = end + 1;
    }
    return fence;
  }

  std::vector<Line> parse(std::string_view page, std::string_view fence, bool cut, const Opens& opens) {
    // A leading line keeps a `---` at the top of the page from reading as front matter.
    std::string text(fence);
    text += '\n';
    text += page;
    const auto note = desk::notes::Note::parse(std::move(text));
    std::vector<Line> lines;
    lines.reserve(note.lines().size());
    std::size_t at = 0;
    for (std::size_t i = 1; i < note.lines().size(); ++i) {
      const desk::notes::Line& source = note.lines()[i];
      Line line;
      line.first = at;
      line.end = at + source.content.size();
      line.next = line.end + source.ending.size();
      line.code = source.code || (cut && i == 1);
      if (!line.code) {
        line.kind = source.kind;
        line.done = source.done;
        line.key = source.key;
      }
      mark(line, source.content, source, opens);
      at = line.next;
      lines.push_back(std::move(line));
    }
    if (page.empty() || page.ends_with('\n')) {
      Line last;
      last.first = last.end = last.next = last.words = last.shownEnd = page.size();
      last.blank = true;
      last.code = !fenceAfter(page, fence).empty();
      lines.push_back(std::move(last));
    }
    return lines;
  }

  std::size_t lineAt(const std::vector<Line>& lines, std::size_t at) {
    const auto after = std::ranges::upper_bound(lines, at, {}, &Line::first);
    return after == lines.begin() ? 0 : static_cast<std::size_t>(after - lines.begin()) - 1;
  }

  TextSpans spans(const std::vector<Line>& lines, const Look& look) {
    TextSpans out;
    TextSpan all = look.body;
    all.first = 0;
    all.last = std::numeric_limits<std::uint32_t>::max();
    out.push_back(all);
    const auto byte = [](std::size_t at) { return static_cast<std::uint32_t>(at); };
    for (std::size_t i = 0; i < lines.size(); ++i) {
      const Line& line = lines[i];
      const Line* before = i > 0 ? &lines[i - 1] : nullptr;
      const Line* after = i + 1 < lines.size() ? &lines[i + 1] : nullptr;
      // A list item's own room above it, and that of the item before. A plain line right after a list, or the empty one
      // at the end where it will stand, keeps the list's rhythm.
      const bool underList = before != nullptr && list(*before);
      const bool trails = underList && !list(line) && line.kind != LineKind::Heading && line.pictures.empty()
          && (!line.blank || line.first == line.next);
      const float pads = (list(line) || trails ? look.listPad : 0.0F) + (underList ? look.listPad : 0.0F);
      // How far a list line's words start in.
      const float column = look.indent * static_cast<float>(line.level)
          + (line.kind == LineKind::Bullet ? look.bulletIndent : look.indent);
      if (line.first == line.next) {
        // The empty last line stands where its text will: as far below a heading as a paragraph.
        const bool headed = before != nullptr && !before->blank && before->kind == LineKind::Heading;
        const float above = !headed ? pads : title(*before) ? look.afterTitle : look.afterSection;
        if (above > 0.0F) {
          TextSpan gap;
          gap.first = gap.last = byte(line.first);
          gap.above = above;
          out.push_back(gap);
        }
        continue;
      }
      TextSpan type;
      if (line.kind == LineKind::Heading) {
        type = title(line) ? look.title : look.section;
      } else if (list(line)) {
        type.lineHeight = look.listLine - 2.0F * look.listPad;
        type.hang = column;
      } else if (!line.pictures.empty()) {
        // The space below is part of the row of pictures; before a section, its own gap adds to the smaller one.
        const bool near = after != nullptr
            && (!after->pictures.empty()
                || section(*after)
                || (after->blank && i + 2 < lines.size() && section(lines[i + 2])));
        type.lineHeight = (look.pictureRow ? look.pictureRow(line) : look.pictureHeight)
            + (near ? look.pictureGap : look.afterPicture);
      } else if (line.blank && !line.code) {
        if (after != nullptr && section(*after)) {
          type.lineHeight = before != nullptr && list(*before) ? look.afterList : look.beforeSection;
        } else if (before != nullptr && section(*before)) {
          type.lineHeight = after == nullptr   ? look.afterSection
              : !after->pictures.empty()       ? look.beforePicture
              : list(*after)                   ? look.beforeList
                                               : look.afterSection;
        } else if (before != nullptr && title(*before)) {
          type.lineHeight = look.afterTitle;
        }
      }
      // Without a blank line between them, the heading's gap goes above the next paragraph.
      if (before != nullptr && !before->blank && !line.blank) {
        const bool row = !line.pictures.empty();
        const float into = row ? look.beforePicture : list(line) ? look.beforeList : look.afterSection;
        float below = section(*before) ? into : title(*before) ? look.afterTitle : 0.0F;
        if (row && before->pictures.empty()) {
          below = std::max(below, look.pictureGap);
        }
        const float above = !section(line) ? 0.0F : list(*before) ? look.afterList : look.beforeSection;
        type.above = std::max(below, above);
      }
      type.above += pads;
      if (type.size > 0.0F || type.lineHeight > 0.0F || type.above > 0.0F) {
        type.first = byte(line.first);
        type.last = byte(line.next);
        out.push_back(type);
      }

      const auto conceal = [&](std::size_t first, std::size_t last, float width, bool caretAfter) {
        TextSpan span;
        span.first = byte(first);
        span.last = byte(last);
        span.conceal = width;
        span.caretAfter = caretAfter;
        out.push_back(span);
      };
      const auto marked = out.size();
      if (!line.pictures.empty()) {
        conceal(line.first, line.end, look.pictureWidth, true);
        continue;
      }
      if (line.words > line.first) {
        conceal(line.first, line.words, list(line) ? column : 0.0F, true);
      }
      for (const Range& highlight : line.highlights) {
        conceal(highlight.begin - 2, highlight.begin, 0.0F, false);
        conceal(highlight.end, highlight.end + 2, 0.0F, true);
      }
      if (line.whenMark) {
        const bool trailing = line.whenMark->begin >= line.shownEnd;
        const float width = look.chipWidth ? look.chipWidth(*line.when) : 0.0F;
        conceal(line.whenMark->begin, line.whenMark->end, width + (trailing ? look.chipGap : 0.0F), false);
      }
      if (line.keyMark) {
        conceal(line.keyMark->begin, line.keyMark->end, 0.0F, false);
      }
      if (line.done && line.words < line.shownEnd) {
        TextSpan span;
        span.first = byte(line.words);
        span.last = byte(line.shownEnd);
        span.ink = look.doneInk;
        out.push_back(span);
      }
      // After the done ink: a link keeps its own.
      for (const Link& link : line.links) {
        if (link.kind == Link::Kind::Words) {
          conceal(link.whole.begin, link.words.begin, 0.0F, false);
          conceal(link.words.end, link.whole.end, 0.0F, true);
        }
        TextSpan span;
        span.first = byte(link.words.begin);
        span.last = byte(link.words.end);
        span.ink = look.linkInk;
        out.push_back(span);
      }
      std::ranges::stable_sort(out.begin() + static_cast<std::ptrdiff_t>(marked), out.end(), {}, &TextSpan::first);
    }
    return out;
  }

  std::optional<Edit>
  titled(std::string_view head, std::size_t size, std::size_t first, std::size_t last, std::string_view inserted) {
    constexpr std::string_view kMark = "# ";
    if (size == 0 && !inserted.empty() && !ownStart(inserted)) {
      std::string text = std::string(kMark) + std::string(inserted);
      const std::size_t caret = text.size();
      return Edit{0, 0, std::move(text), caret, caret};
    }
    if (inserted.empty() && head == kMark && first == kMark.size() && last == size && first < last) {
      return Edit{0, size, "", 0, 0};
    }
    return std::nullopt;
  }

  std::optional<Edit> apart(
      std::string_view page, const std::vector<Line>& lines, std::size_t first, std::size_t last,
      std::string_view inserted
  ) {
    const std::size_t end = first + inserted.size();
    // The byte at `at` once the change is made.
    const auto after = [&](std::size_t at) {
      if (at < first) {
        return page[at];
      }
      if (at < end) {
        return inserted[at - first];
      }
      return at - end + last < page.size() ? page[at - end + last] : '\n';
    };
    const auto word = [](char c) { return !space(c) && c != '\n' && c != '\r'; };
    bool front = false;
    bool back = false;
    if (last < page.size() && end > 0) {
      const auto time = timeOf(page, lines[lineAt(lines, last)]);
      front = time && time->begin == last && word(after(end - 1));
    }
    if (first > 0) {
      const auto time = timeOf(page, lines[lineAt(lines, first)]);
      back = time && time->end == first && word(after(first));
    }
    if (!front && !back) {
      return std::nullopt;
    }
    std::string put(inserted);
    if (back) {
      put.insert(0, 1, ' ');
    }
    if (front && (!back || !inserted.empty())) {
      put += ' ';
    }
    const std::size_t caret = first + inserted.size() + (back && !inserted.empty() ? 1 : 0);
    return Edit{first, last, std::move(put), caret, caret};
  }

  std::optional<Edit> typed(std::string_view page, const std::vector<Line>& lines, Cursor at, std::string_view text) {
    if (at.anchor != at.caret || text.empty()) {
      return std::nullopt;
    }
    const Line& line = lines[lineAt(lines, at.caret)];
    if (!line.pictures.empty() && !text.starts_with('\n')) {
      const std::string eol(eolOf(page));
      if (at.caret == line.first) {
        return insert(line.first, std::string(text) + eol, line.first + text.size());
      }
      return insert(line.end, eol + std::string(text), line.end + eol.size() + text.size());
    }
    if (text == " " && !line.code) {
      const auto before = slice(page, line.first, at.caret);
      const auto indent = indentOf(before);
      if (const auto rest = before.substr(indent); rest == "[]" || rest == "- []") {
        const std::string_view check = "- [ ] ";
        const auto caret = line.first + indent + check.size();
        return Edit{line.first + indent, at.caret, std::string(check), caret, caret};
      }
    }
    return std::nullopt;
  }

  std::optional<Edit> enter(std::string_view page, const std::vector<Line>& lines, Cursor at) {
    if (at.anchor != at.caret) {
      return std::nullopt;
    }
    const Line& line = lines[lineAt(lines, at.caret)];
    if (line.code) {
      return std::nullopt;
    }
    const std::string eol(eolOf(page));
    if (!line.pictures.empty()) {
      return at.caret == line.first ? insert(line.first, eol, line.first) : insert(line.end, eol, line.end + eol.size());
    }
    if (list(line)) {
      if (line.words == line.shownEnd && !line.keyMark && !line.whenMark) {
        return Edit{line.first, line.end, {}, line.first, line.first};
      }
      const std::string prefix = prefixOf(page, line);
      const auto added = eol.size() + prefix.size();
      if (at.caret >= line.shownEnd) {
        return insert(line.end, eol + prefix, line.end + added);
      }
      if (at.caret <= line.words) {
        return insert(line.first, prefix + eol, at.caret + added);
      }
      return insert(at.caret, eol + prefix, at.caret + added);
    }
    if (line.shownEnd < line.end && at.caret >= line.shownEnd) {
      return insert(line.end, eol, line.end + eol.size());
    }
    return std::nullopt;
  }

  std::optional<Edit> backspace(std::string_view page, const std::vector<Line>& lines, Cursor at) {
    if (at.anchor != at.caret) {
      return std::nullopt;
    }
    const auto index = lineAt(lines, at.caret);
    const Line& line = lines[index];
    if (line.code) {
      return std::nullopt;
    }
    if (at.caret == line.words && line.words > line.first) {
      return Edit{line.first, line.words, {}, line.first, line.first};
    }
    if (!line.pictures.empty() && at.caret > line.first) {
      auto from = slice(page, 0, line.pictures.back().begin).rfind("![");
      while (from > line.first && space(page[from - 1])) {
        --from;
      }
      return Edit{from, line.end, {}, from, from};
    }
    if (at.caret == line.first && index > 0) {
      const Line& before = lines[index - 1];
      if (!before.pictures.empty()) {
        return line.blank ? std::nullopt : std::optional(move(before.end));
      }
      if (!before.code && tail(before)) {
        return join(page, before, line);
      }
      return std::nullopt;
    }
    const auto caret = pastMarks(wrapped(line), at.caret, false);
    if (caret <= line.first) {
      return std::nullopt;
    }
    const auto previous = static_cast<std::size_t>(g_utf8_prev_char(page.data() + caret) - page.data());
    return emptied(page, line, previous);
  }

  std::optional<Edit> del(std::string_view page, const std::vector<Line>& lines, Cursor at) {
    if (at.anchor != at.caret) {
      return std::nullopt;
    }
    const auto index = lineAt(lines, at.caret);
    const Line& line = lines[index];
    if (line.code) {
      return std::nullopt;
    }
    if (at.caret >= line.shownEnd && index + 1 < lines.size()) {
      const Line& after = lines[index + 1];
      if (!line.pictures.empty()) {
        return after.blank ? std::nullopt : std::optional(move(after.words));
      }
      if (!after.pictures.empty()) {
        return line.blank ? std::nullopt : std::optional(move(after.end));
      }
      if (after.code) {
        return std::nullopt;
      }
      if (line.blank) {
        if (after.words == after.first) {
          return std::nullopt;
        }
        const auto caret = line.first + (after.words - after.first);
        return Edit{line.first, after.first, {}, caret, caret};
      }
      if (tail(line) || after.words > after.first) {
        return join(page, line, after);
      }
      return std::nullopt;
    }
    const auto caret = pastMarks(wrapped(line), at.caret, true);
    return caret < line.end ? emptied(page, line, caret) : std::nullopt;
  }

  std::optional<Edit> toggleDone(std::string_view page, const std::vector<Line>& lines, std::size_t line, Cursor at) {
    if (line >= lines.size() || lines[line].code || lines[line].kind != LineKind::Check) {
      return std::nullopt;
    }
    return byNote(page, lines[line], at, [&](desk::notes::Note& note) { return note.setDone(1, !lines[line].done); });
  }

  std::optional<Edit> toggleKey(std::string_view page, const std::vector<Line>& lines, std::size_t line, Cursor at) {
    if (line >= lines.size() || lines[line].code || lines[line].blank || !lines[line].pictures.empty()) {
      return std::nullopt;
    }
    return byNote(page, lines[line], at, [&](desk::notes::Note& note) { return note.setKey(1, !lines[line].key); });
  }

  std::optional<Edit>
  setWhen(std::string_view page, const std::vector<Line>& lines, std::size_t line, Cursor at, const std::optional<When>& when) {
    if (line >= lines.size() || lines[line].code || !lines[line].pictures.empty() || whenOf(page, lines[line]) == when) {
      return std::nullopt;
    }
    std::optional<Edit> edit =
        byNote(page, lines[line], at, [&](desk::notes::Note& note) { return note.setWhen(1, when); });
    if (!edit) {
      return std::nullopt;
    }
    // Only what differs, so that a caret elsewhere on the line stays where it is.
    const std::string_view old = slice(page, edit->first, edit->last);
    const std::string& now = edit->text;
    const auto continues = [](char c) { return (static_cast<unsigned char>(c) & 0xC0U) == 0x80U; };
    const std::size_t common = std::min(old.size(), now.size());
    std::size_t first = 0;
    while (first < common && old[first] == now[first]) {
      ++first;
    }
    while (first > 0 && first < now.size() && continues(now[first])) {
      --first;
    }
    std::size_t tail = 0;
    while (tail < common - first && old[old.size() - tail - 1] == now[now.size() - tail - 1]) {
      ++tail;
    }
    while (tail > 0 && continues(now[now.size() - tail])) {
      --tail;
    }
    edit->last -= tail;
    edit->first += first;
    edit->text = now.substr(first, now.size() - first - tail);
    const auto moved = [&](std::size_t p) {
      if (p <= edit->first) {
        return p;
      }
      return p >= edit->last ? p - (edit->last - edit->first) + edit->text.size() : edit->first + edit->text.size();
    };
    edit->anchor = moved(at.anchor);
    edit->caret = moved(at.caret);
    return edit;
  }

  std::optional<When> whenOf(std::string_view page, const Line& line) {
    const auto note = desk::notes::Note::parse("\n" + std::string(slice(page, line.first, line.end)) + "\n");
    return note.lines().size() > 1 ? note.lines()[1].when : std::nullopt;
  }

  std::optional<Edit> toggleList(std::string_view page, const std::vector<Line>& lines, Cursor at, LineKind kind) {
    const auto start = std::min(at.anchor, at.caret);
    const auto end = std::max(at.anchor, at.caret);
    const auto top = lineAt(lines, start);
    auto bottom = lineAt(lines, end);
    if (bottom > top && end == lines[bottom].first) {
      --bottom;
    }
    const auto applies = [&](const Line& line) {
      return !line.code && line.pictures.empty() && line.kind != LineKind::Heading && (!line.blank || top == bottom);
    };
    bool any = false;
    bool all = true;
    for (auto i = top; i <= bottom; ++i) {
      if (applies(lines[i])) {
        any = true;
        all = all && lines[i].kind == kind;
      }
    }
    if (!any) {
      return std::nullopt;
    }
    Edit edit{lines[top].first, lines[bottom].end, {}, at.anchor, at.caret};
    const std::string_view mark = kind == LineKind::Check ? " [ ] " : " ";
    for (auto i = top; i <= bottom; ++i) {
      const Line& line = lines[i];
      const auto content = slice(page, line.first, line.end);
      const auto indent = indentOf(content);
      // How long the line's mark is before and after, counted from its start.
      std::size_t was = indent;
      std::size_t now = indent;
      std::string out(content);
      if (applies(line)) {
        if (list(line)) {
          was = line.words - line.first;
        }
        if (all) {
          out = std::string(content.substr(0, indent)) + std::string(content.substr(was));
        } else if (line.kind != kind) {
          const char bullet = list(line) ? content[indent] : '-';
          out = std::string(content.substr(0, indent)) + bullet + std::string(mark);
          now = out.size();
          out += content.substr(was);
        } else {
          now = was;
        }
      } else {
        was = now = 0;
      }
      const auto at0 = edit.first + edit.text.size();
      // An offset inside the line ending, such as between CR and LF, counts as the line's end.
      const auto map = [&](std::size_t offset, std::size_t& result) {
        if (offset >= line.first && (offset <= line.end || offset < line.next)) {
          const auto column = std::min(offset, line.end) - line.first;
          result = at0 + (column < was ? now : column - was + now);
        }
      };
      map(at.anchor, edit.anchor);
      map(at.caret, edit.caret);
      edit.text += out;
      if (i < bottom) {
        edit.text += slice(page, line.end, line.next);
      }
    }
    const auto beyond = [&](std::size_t offset, std::size_t& result) {
      if (offset > edit.last) {
        result = offset - edit.last + edit.first + edit.text.size();
      }
    };
    beyond(at.anchor, edit.anchor);
    beyond(at.caret, edit.caret);
    return edit;
  }

  std::optional<Edit> toggleHighlight(std::string_view page, const std::vector<Line>& lines, Cursor at) {
    auto start = std::min(at.anchor, at.caret);
    auto end = std::max(at.anchor, at.caret);
    const auto index = lineAt(lines, start);
    const Line& line = lines[index];
    if (lineAt(lines, end) != index || line.code || !line.pictures.empty()) {
      return std::nullopt;
    }
    for (const Range& highlight : line.highlights) {
      if (start >= highlight.begin - 2 && end <= highlight.end + 2) {
        const auto inside = [&](std::size_t offset) { return std::clamp(offset, highlight.begin, highlight.end) - 2; };
        return Edit{
            highlight.begin - 2, highlight.end + 2, std::string(slice(page, highlight.begin, highlight.end)),
            inside(at.anchor), inside(at.caret)
        };
      }
      if (start < highlight.end + 2 && end > highlight.begin - 2) {
        return std::nullopt;
      }
    }
    start = std::max(start, line.words);
    end = std::min(end, line.shownEnd);
    while (start < end && space(page[start])) {
      ++start;
    }
    while (end > start && space(page[end - 1])) {
      --end;
    }
    if (start >= end) {
      return std::nullopt;
    }
    // A highlight holds a link whole or lies inside its words: never across its marks.
    for (const Link& link : line.links) {
      const bool apart = end <= link.whole.begin || start >= link.whole.end;
      const bool around = start <= link.whole.begin && end >= link.whole.end;
      const bool within = link.kind == Link::Kind::Words && start >= link.words.begin && end <= link.words.end;
      if (!apart && !around && !within) {
        return std::nullopt;
      }
    }
    const std::string marked = "==" + std::string(slice(page, start, end)) + "==";
    // Marks that would not read back as this highlight (inside `code`, beside `=`) are not written.
    const std::string changed = std::string(slice(page, line.first, start)) + marked + std::string(slice(page, end, line.end));
    const auto note = desk::notes::Note::parse("\n" + changed);
    const Range wanted{start - line.first + 2, end - line.first + 2};
    if (note.lines().size() != 2 || !std::ranges::contains(note.lines()[1].highlights, wanted)
        || !picturesOf(changed, desk::notes::links(changed)).empty()) {
      return std::nullopt;
    }
    const bool forward = at.anchor <= at.caret;
    return Edit{start, end, marked, forward ? start + 2 : end + 2, forward ? end + 2 : start + 2};
  }

  Attached attached(const std::filesystem::path& file, const std::filesystem::path& folder) {
    const std::filesystem::path relative = folder.empty() ? file : file.lexically_relative(folder);
    char* readable = g_utf8_make_valid(file.filename().c_str(), -1);
    std::string name = readable;
    g_free(readable);
    // Bytes that would end the label or open a code span.
    for (char& c : name) {
      c = c == '[' ? '(' : c == ']' ? ')' : c == '`' ? '\'' : c == '\\' ? ' ' : c;
    }
    const bool picture = DirectoryScanner::isImagePath(file) || g_ascii_strcasecmp(file.extension().c_str(), ".svg") == 0;
    return {std::move(name), uri::encodeComponent(relative.generic_string(), "/"), picture};
  }

  Dropped dropped(std::string_view content, std::size_t column, std::span<const Attached> files, bool code) {
    constexpr std::size_t kPicturesInLine = 3;
    std::string words;
    std::vector<std::string> pictures;
    std::size_t count = 0;
    for (const Attached& file : files) {
      const std::string link = std::format("[{}]({})", file.name, file.target);
      if (!file.picture) {
        words += (words.empty() ? "" : " ") + link;
      } else if (count++ % kPicturesInLine == 0) {
        pictures.push_back("!" + link);
      } else {
        pictures.back() += " !" + link;
      }
    }

    const Line line = parse(content).front();
    Dropped out{std::string(content), {}, content.size(), 0};
    if (code) {
      // Both kinds stay for the lines below.
    } else if (line.blank && !line.code) {
      if (!words.empty()) {
        out.content = std::exchange(words, {});
        out.column = 0;
      } else if (!pictures.empty()) {
        out.content = std::move(pictures.front());
        pictures.erase(pictures.begin());
        out.column = 0;
      }
    } else if (!words.empty() && !line.code && line.pictures.empty()) {
      column = std::clamp(column, line.words, line.shownEnd);
      // Never inside a code span, a link or a time.
      for (std::size_t i = 0; i < column;) {
        if (content[i] == '`') {
          i = desk::notes::pastCode(content, i);
          column = std::max(column, i);
        } else {
          i += content[i] == '\\' ? 2 : 1;
        }
      }
      for (const Link& link : desk::notes::links(content)) {
        if (column > link.whole.begin && column < link.whole.end) {
          column = link.whole.end;
        }
      }
      if (line.whenMark && column > line.whenMark->begin && column < line.whenMark->end) {
        column = line.whenMark->end;
      }
      for (const Range& highlight : line.highlights) {
        if (column + 2 > highlight.begin && column < highlight.begin) {
          column = highlight.begin;
        } else if (column > highlight.end && column < highlight.end + 2) {
          column = highlight.end + 2;
        }
      }
      while (column > 0 && column < content.size() && (static_cast<unsigned char>(content[column]) & 0xC0U) == 0x80U) {
        --column;
      }
      if (column > 0 && !space(content[column - 1])) {
        words.insert(0, " ");
      }
      if (column < line.shownEnd && !space(content[column])) {
        words += ' ';
      }
      out.content.insert(column, words);
      out.column = column;
      out.inserted = words.size();
      words.clear();
    }
    if (!words.empty()) {
      out.after.push_back(std::move(words));
    }
    std::ranges::move(pictures, std::back_inserter(out.after));
    return out;
  }

} // namespace notes::marks
