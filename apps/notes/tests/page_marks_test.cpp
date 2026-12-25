#include "page_marks.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <glib.h>
#include <random>

using namespace notes::marks;

namespace {

  std::string g_case;

  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "page_marks: %s\n--- page ---\n%s\n--- end ---\n", what, g_case.c_str());
      std::exit(1);
    }
  }

  std::string apply(std::string page, const Edit& edit) {
    check(edit.first <= edit.last && edit.last <= page.size(), "edit outside the text");
    page.replace(edit.first, edit.last - edit.first, edit.text);
    check(edit.anchor <= page.size() && edit.caret <= page.size(), "selection outside the text");
    check(g_utf8_validate(page.data(), static_cast<gssize>(page.size()), nullptr), "edit cuts a character");
    return page;
  }

  std::string randomPage(std::mt19937& random) {
    constexpr std::array prefixes{"", "",     "",       "# ",     "## ",    "### ", "- ",
                                  "* ", "- [ ] ", "- [x] ", "  - ", "    - [ ] ", "```", "---"};
    constexpr std::array words{"a",  "bb",    "ghi",  "é",  "👩‍👩‍👧",          "שלום",  "==",
                               "`",  "#key",  "#",    "(",  "[]",           "[ ]",   "-",
                               "@2026-12-24", "@2026-12-24 16:00", "@2026-13-01", "=", "x@y",
                               "[w](https://e.org/a)", "[doc](f.pdf)", "[no](javascript:x)", "https://e.org/p"};
    constexpr std::array pictures{"![](a.png)", "![x](b%20c.jpg) ![](d(1).jpg)", "![](https://e.org/f.png)", "![](g.png) h"};
    const auto pick = [&](const auto& from) { return std::string(from[random() % from.size()]); };
    std::string page;
    const auto lines = random() % 8;
    for (std::size_t line = 0; line <= lines; ++line) {
      if (random() % 9 == 0) {
        page += pick(pictures);
      } else {
        page += pick(prefixes);
        const auto count = random() % 6;
        for (std::size_t word = 0; word < count; ++word) {
          if (word > 0 && random() % 4 != 0) {
            page += ' ';
          }
          page += pick(words);
        }
        if (random() % 8 == 0) {
          page += "  ";
        }
      }
      if (line < lines || random() % 2 == 0) {
        page += random() % 10 == 0 ? "\r\n" : "\n";
      }
    }
    return page;
  }

  Look look() {
    Look out;
    out.body.size = 15;
    out.body.lineHeight = 24;
    out.title.size = 28;
    out.title.lineHeight = 36;
    out.section.size = 17;
    out.section.lineHeight = 24;
    out.listLine = 36;
    out.listPad = 6;
    out.bulletIndent = 28;
    out.pictureHeight = 136;
    out.pictureGap = 8;
    out.beforePicture = 12;
    out.afterPicture = 20;
    out.pictureWidth = 640;
    out.indent = 28;
    out.chipGap = 12;
    out.afterTitle = 16;
    out.beforeSection = 20;
    out.afterSection = 8;
    out.afterList = 18;
    out.beforeList = 6;
    out.doneInk = 0x112233ffU;
    out.linkInk = 0x445566ffU;
    out.chipWidth = [](const When&) { return 40.0F; };
    return out;
  }

  bool opensPdf(std::string_view target) { return target == "f.pdf"; }

  std::vector<Line> parsed(std::string_view page) { return parse(page, {}, false, opensPdf); }

  // What the two snippets that open show.
  std::string unlinked(std::string text) {
    for (const auto& [link, shown] : {std::pair{"[w](https://e.org/a)", "w"}, std::pair{"[doc](f.pdf)", "doc"}}) {
      const std::string from = link;
      for (auto at = text.find(from); at != std::string::npos; at = text.find(from, at)) {
        text.replace(at, from.size(), shown);
      }
    }
    return text;
  }

  std::string bare(std::string_view text) {
    std::string out;
    for (const char c : text) {
      if (c != ' ' && c != '\t') {
        out += c;
      }
    }
    return out;
  }

  void checkSpans(const std::string& page, const std::vector<Line>& lines) {
    const TextSpans all = spans(lines, look());
    std::size_t concealedTo = 0;
    std::size_t typedTo = 0;
    std::vector<bool> hidden(page.size(), false);
    for (std::size_t i = 1; i < all.size(); ++i) {
      const TextSpan& span = all[i];
      check(span.first >= all[i - 1].first || i == 1, "spans out of order");
      if (span.first == span.last) {
        check(span.first == page.size() && page.ends_with('\n') && span.above > 0.0F && i + 1 == all.size(), "span of nothing");
        continue;
      }
      check(span.first < span.last && span.last <= page.size(), "span outside the text");
      check((static_cast<unsigned char>(page[span.first]) & 0xC0U) != 0x80U, "span starts inside a character");
      check(span.last == page.size() || (static_cast<unsigned char>(page[span.last]) & 0xC0U) != 0x80U,
            "span ends inside a character");
      if (span.conceal >= 0.0F) {
        check(span.first >= concealedTo, "concealed ranges overlap");
        concealedTo = span.last;
        for (std::size_t at = span.first; at < span.last; ++at) {
          check(page[at] != '\n' && page[at] != '\r', "a line ending is concealed");
          hidden[at] = true;
        }
      } else if (span.ink == 0U) {
        check(span.first >= typedTo, "line types overlap");
        typedTo = span.last;
      }
    }
    const auto note = desk::notes::Note::parse("\n" + page);
    for (std::size_t i = 0; i + 1 < note.lines().size(); ++i) {
      const Line& line = lines[i];
      std::string shown;
      for (auto at = line.first; at < line.end; ++at) {
        if (!hidden[at]) {
          shown += page[at];
        }
      }
      const auto content = std::string_view(page).substr(line.first, line.end - line.first);
      if (line.code) {
        check(shown == content, "code keeps its marks");
      } else if (!line.pictures.empty()) {
        check(shown.empty(), "a picture line shows text");
        check(content.substr(content.find_first_not_of(" \t")).starts_with("!["), "not a picture line");
      } else if (content.find('`') == std::string_view::npos) {
        // A link inside a code span stays as it is, so such lines are not predicted here.
        check(bare(shown) == bare(unlinked(desk::notes::plainText(note.lines()[i + 1]))), "concealed bytes are not only marks");
      }
    }
  }

  // A file dropped on a byte of a line becomes a link there and leaves the rest of the line.
  void checkDrop(const std::string& page, const std::vector<Line>& lines, std::mt19937& random) {
    const std::array files{Attached{"f.pdf", "f.pdf", false}};
    for (const Line& line : lines) {
      // In a code block everything is literal text.
      if (line.code) {
        continue;
      }
      const std::string content = page.substr(line.first, line.end - line.first);
      const auto made = dropped(content, content.empty() ? 0 : random() % (content.size() + 1), files);
      check(g_utf8_validate(made.content.c_str(), -1, nullptr), "a drop cuts a character");
      if (made.content == content) {
        check(!made.after.empty() && made.after.front() == "[f.pdf](f.pdf)", "the dropped file is nowhere");
        continue;
      }
      check(made.after.empty(), "a dropped link is there twice");
      if (made.inserted > 0) {
        check(made.content.size() == content.size() + made.inserted && made.content.compare(0, made.column, content, 0, made.column) == 0
                  && made.content.compare(made.column + made.inserted, std::string::npos, content, made.column) == 0,
              "a drop changes the line's text");
      }
      const auto after = parsed(made.content);
      // A blank put after mark characters alone, such as `-` or `* [ ]`, makes that mark, as when typed.
      const bool typed = (line.kind == LineKind::Text || line.kind == LineKind::Bullet)
          && content.substr(0, made.column).find_first_not_of(" -*+#[]") == std::string::npos;
      check(after.front().kind == line.kind || line.blank || typed, "a drop changes what the line is");
      check(content.find('`') != std::string::npos
                || std::ranges::any_of(after.front().links, [&](const Link& link) {
                     return made.content.substr(link.target.begin, link.target.end - link.target.begin) == "f.pdf";
                   }),
            "the dropped file is no link");
    }
  }

  void checkWithin(const Edit& edit, const std::vector<Line>& lines, std::size_t top, std::size_t bottom) {
    check(edit.first >= lines[top].first && edit.last <= lines[bottom].next, "an edit changes another line");
  }

  void checkEdits(const std::string& page, const std::vector<Line>& lines, std::mt19937& random) {
    const auto boundary = [&] {
      std::size_t at = random() % (page.size() + 1);
      while (at < page.size() && (static_cast<unsigned char>(page[at]) & 0xC0U) == 0x80U) {
        ++at;
      }
      return at;
    };
    const auto one = boundary();
    const Cursor caret{one, one};
    const Cursor range{boundary(), boundary()};
    const auto index = lineAt(lines, one);
    const auto above = index > 0 ? index - 1 : index;
    const auto below = std::min(index + 1, lines.size() - 1);
    for (const auto& edit : {typed(page, lines, caret, " "), typed(page, lines, caret, "a"), enter(page, lines, caret),
                             backspace(page, lines, caret), del(page, lines, caret)}) {
      if (edit) {
        apply(page, *edit);
        checkWithin(*edit, lines, above, below);
      }
    }

    for (std::size_t line = 0; line < lines.size(); ++line) {
      if (const auto edit = toggleDone(page, lines, line, caret)) {
        checkWithin(*edit, lines, line, line);
        const auto next = apply(page, *edit);
        const auto back = toggleDone(next, parsed(next), line, caret);
        // `[X]` comes back as `[x]`.
        check(back && (apply(next, *back) == page || page.find("[X]") != std::string::npos), "done twice");
      }
      if (const auto edit = toggleKey(page, lines, line, caret); edit) {
        checkWithin(*edit, lines, line, line);
        const auto next = apply(page, *edit);
        if (!lines[line].key) {
          const auto back = toggleKey(next, parsed(next), line, {edit->anchor, edit->caret});
          check(back && apply(next, *back) == page, "key twice");
        }
      }
    }

    using namespace std::chrono_literals;
    const When moment{2027y / 1 / 4, random() % 2 == 0 ? std::optional(std::chrono::minutes(random() % 1440)) : std::nullopt};
    for (std::size_t line = 0; line < lines.size(); ++line) {
      const bool takes = !lines[line].code && lines[line].pictures.empty();
      const auto edit = setWhen(page, lines, line, caret, moment);
      check(edit.has_value() == takes, "a time goes on every line but code and pictures");
      if (!edit) {
        continue;
      }
      checkWithin(*edit, lines, line, line);
      const auto next = apply(page, *edit);
      const auto made = parsed(next);
      check(made.size() == lines.size() && whenOf(next, made[line]) == moment, "the line has the time");
      const auto kept = [](std::string_view text, std::size_t at) { return at == text.size() || (static_cast<unsigned char>(text[at]) & 0xC0U) != 0x80U; };
      check(kept(next, edit->caret), "the caret is inside a character");
      // A caret outside the change stays beside the same text.
      if (caret.caret > edit->last) {
        check(next.substr(edit->caret) == page.substr(caret.caret), "the caret left its place");
      } else if (caret.caret <= edit->first) {
        check(edit->caret == caret.caret, "the caret left its place");
      }
      const Cursor there{edit->anchor, edit->caret};
      check(!setWhen(next, made, line, there, moment), "writing it again changes nothing");
      const auto gone = setWhen(next, made, line, there, std::nullopt);
      check(gone.has_value(), "it can be taken away");
      checkWithin(*gone, made, line, line);
      const auto back = apply(next, *gone);
      // A line with a time of its own, or blanks at its end, comes back otherwise.
      if (!whenOf(page, lines[line]) && !page.substr(lines[line].first, lines[line].end - lines[line].first).ends_with(' ')) {
        check(back == page, "added and taken away leaves the line as it was");
      }
    }

    for (const auto kind : {LineKind::Check, LineKind::Bullet}) {
      const auto edit = toggleList(page, lines, range, kind);
      if (!edit) {
        continue;
      }
      const auto top = lineAt(lines, std::min(range.anchor, range.caret));
      const auto bottom = lineAt(lines, std::max(range.anchor, range.caret));
      checkWithin(*edit, lines, top, bottom);
      const auto next = apply(page, *edit);
      // Plain lines that all became `kind`: a bullet put before `[ ]` makes a check line instead.
      const auto made = parsed(next);
      bool plain = true;
      for (auto i = top; i <= bottom; ++i) {
        plain = plain && lines[i].kind == LineKind::Text && made[i].kind == kind;
      }
      if (plain) {
        const auto back = toggleList(next, made, {edit->anchor, edit->caret}, kind);
        check(back && apply(next, *back) == page, "list twice");
      }
    }

    if (const auto edit = toggleHighlight(page, lines, range)) {
      checkWithin(*edit, lines, lineAt(lines, std::min(range.anchor, range.caret)),
                  lineAt(lines, std::max(range.anchor, range.caret)));
      const auto next = apply(page, *edit);
      if (edit->text.size() > edit->last - edit->first) {
        const auto back = toggleHighlight(next, parsed(next), {edit->anchor, edit->caret});
        check(back && apply(next, *back) == page, "highlight twice");
      }
    }
  }

  using Key = std::optional<Edit> (*)(std::string_view, const std::vector<Line>&, Cursor);

  // `|` marks the caret before and after.
  void expect(Key key, std::string before, std::string_view after) {
    g_case = before;
    const auto caret = before.find('|');
    before.erase(caret, 1);
    const auto edit = key(before, parsed(before), {caret, caret});
    check(edit.has_value(), "the key was left to the field");
    auto result = apply(before, *edit);
    result.insert(edit->caret, "|");
    if (result != after) {
      g_case += "\n--- got ---\n" + result;
      check(false, "unexpected edit");
    }
  }

  std::optional<Edit> space(std::string_view page, const std::vector<Line>& lines, Cursor at) {
    return typed(page, lines, at, " ");
  }

  void behaviour() {
    const auto timed = [](std::string page, std::size_t line, std::optional<When> when, std::string_view after) {
      g_case = page;
      const auto edit = setWhen(page, parsed(page), line, {}, when);
      check(edit && apply(page, *edit) == after, "unexpected time edit");
    };
    const When day{std::chrono::year(2026) / 12 / 28, std::nullopt};
    const When four{day.date, std::chrono::minutes(16 * 60)};
    timed("a\n\nb", 1, day, "a\n@2026-12-28\nb");
    timed("- [ ] a #key\r\nb", 0, four, "- [ ] a @2026-12-28 16:00 #key\r\nb");
    timed("- [ ] a @2026-12-24 09:00 and on", 0, day, "- [ ] a @2026-12-28 and on");
    timed("é @2026-12-24\n", 0, std::nullopt, "é\n");

    expect(enter, "- [ ] a| #key", "- [ ] a #key\n- [ ] |");
    expect(enter, "- [x] a @2026-12-24|", "- [x] a @2026-12-24\n- [ ] |");
    expect(enter, "  - [ ] |", "|");
    expect(enter, "- a|b", "- a\n- |b");
    expect(enter, "- |a", "- \n- |a");
    expect(enter, "# Title| #key", "# Title #key\n|");
    expect(backspace, "- [ ] |a", "|a");
    expect(backspace, "## |a", "|a");
    expect(backspace, "- [ ] a #key\n|b", "- [ ] a|b #key");
    expect(backspace, "- [ ] a #key\n|", "- [ ] a| #key");
    expect(backspace, "x ==a|== y", "x | y");
    expect(backspace, "![](a.png) ![](b.png)|", "![](a.png)|");
    expect(del, "a| #key\n- [ ] b @2026-12-24", "a|b @2026-12-24 #key");
    expect(del, "|\n- [ ] b", "- [ ] |b");
    expect(del, "x |==a== y", "x | y");
    expect(space, "[]|", "- [ ] |");
    expect(space, "- []|", "- [ ] |");
    expect(backspace, "x [a](https://e.org)| y", "x | y");
    expect(backspace, "[==a==](f.pdf)|", "|");
    expect(backspace, "==[a](f.pdf)==|", "|");
    expect(del, "x |[a](https://e.org) y", "x | y");
    check(!backspace("[ab](f.pdf)", parsed("[ab](f.pdf)"), {11, 11}), "a longer link's words are the field's to edit");
    check(!toggleHighlight("see [docs](f.pdf) now", parsed("see [docs](f.pdf) now"), {0, 7}), "a highlight across a link's mark");

    g_case = "links";
    const auto links = [](std::string_view page) {
      std::string out;
      for (const Link& link : parsed(page).front().links) {
        out += "|" + std::string(page.substr(link.target.begin, link.target.end - link.target.begin));
      }
      return out;
    };
    check(links("[a](f.pdf) [b](g.pdf) [c](ftp://x) [d](https://e.org) www.e.org mailto:a@b.c")
              == "|f.pdf|https://e.org|mailto:a@b.c",
          "only web addresses and files that open are links");
    check(links("```") .empty() && links("`https://e.org`").empty(), "no link in code");
    check(parsed("![x](https://e.org/a.png)").front().pictures.empty(), "a picture from the web is not loaded");

    g_case = "dropped";
    const std::vector<Attached> files{
        {"a", "a.png", true}, {"f", "f.pdf", false}, {"b", "b.png", true}, {"c", "c.png", true}, {"d", "d.png", true}
    };
    const auto empty = dropped("", 0, files);
    check(empty.content == "[f](f.pdf)" && empty.after == std::vector<std::string>{"![a](a.png) ![b](b.png) ![c](c.png)", "![d](d.png)"},
          "files on an empty line");
    const std::array pictures{Attached{"a", "a.png", true}};
    const auto alone = dropped("text", 2, pictures);
    check(alone.content == "text" && alone.after == std::vector<std::string>{"![a](a.png)"}, "a picture takes a line of its own");
    check(dropped("", 0, pictures).content == "![a](a.png)", "an empty line takes the picture");
    const std::array file{Attached{"f", "f.pdf", false}};
    const auto at = [&](std::string_view content, std::size_t column) { return dropped(content, column, file).content; };
    check(at("hello", 5) == "hello [f](f.pdf)", "a link at the end");
    check(at("hello world", 6) == "hello [f](f.pdf) world", "a link between words");
    check(at("a [w](https://e.org) b", 5) == "a [w](https://e.org) [f](f.pdf) b", "a link moves past a link");
    check(at("- [ ] task #key", 15) == "- [ ] task [f](f.pdf) #key", "a link stays before the key mark");
    check(at("- [ ] task", 0) == "- [ ] [f](f.pdf) task", "a link stays after the check mark");
    check(at("![x](x.png)", 3) == "![x](x.png)", "a picture line takes no link");

    const auto after = dropped("```", 3, files, true);
    const std::vector<std::string> below{"[f](f.pdf)", "![a](a.png) ![b](b.png) ![c](c.png)", "![d](d.png)"};
    check(after.content == "```" && after.after == below, "nothing is written into a code block's last line");

    const auto first = titled("", 0, 0, 0, "W");
    check(first && first->text == "# W" && first->caret == 3, "the first character of a new note starts its title");
    for (const std::string_view own : {"#", "-", "## Part", "- [ ] milk", "1. milk", "![](a.png)", "\n"}) {
      check(!titled("", 0, 0, 0, own), "a new note keeps a mark of its own");
    }
    check(titled("", 0, 0, 0, "#garden") && titled("", 0, 0, 0, "-5 outside"), "words that only look like a mark");
    const auto emptied = titled("# ", 3, 2, 3, "");
    check(emptied && emptied->first == 0 && emptied->last == 3 && emptied->text.empty(), "an emptied title leaves nothing");
    check(!titled("# ", 4, 3, 4, "") && !titled("# ", 3, 2, 3, "b"), "a changed title stays a title");

    const auto named = attached(".files/a b [1].png", "Work");
    check(named.name == "a b (1).png" && named.target == "../.files/a%20b%20%5B1%5D.png" && named.picture, "a file's name and path");
    const auto beside = attached("Work/plan.pdf", "Work");
    check(beside.target == "plan.pdf" && !beside.picture && attached(".files/x.SVG", "").picture, "a file beside the note");

    g_case = "gaps";
    const auto lastGap = [](std::string_view page) {
      const TextSpan last = spans(parsed(page), look()).back();
      return last.first == page.size() && last.last == page.size() ? last.above : 0.0F;
    };
    check(lastGap("# T\n") == 16.0F && lastGap("## S\n") == 8.0F, "the empty line after a heading stands where its text will");
    check(lastGap("# T\n\n") == 0.0F && lastGap("text\n") == 0.0F, "the empty line after a blank line or a paragraph has no gap");
    check(lastGap("- [ ] a\n") == 12.0F, "the empty line after a list item stands where its text will");

    // The paragraph that starts at `first`: the gap above it and the height of each of its rows.
    const auto paragraph = [](std::string_view page, std::size_t from, const Look& with) {
      for (const TextSpan& span : spans(parsed(page), with)) {
        if (span.first == from && span.conceal < 0.0F && span.last > span.first && span.last != 0xFFFFFFFFU) {
          return std::pair{span.above, span.lineHeight};
        }
      }
      return std::pair{0.0F, 0.0F};
    };
    // An item's rows lie 24 apart and items 36: its room is above and below it, not between its own rows.
    check(paragraph("- [ ] a\n- b\ntext", 0, look()) == std::pair{6.0F, 24.0F}, "the first item of a list");
    check(paragraph("- [ ] a\n- b\ntext", 8, look()) == std::pair{12.0F, 24.0F}, "an item under an item");
    check(paragraph("- [ ] a\n- b\ntext", 12, look()).first == 12.0F, "the line under a list keeps its rhythm");

    Look narrow = look();
    narrow.bulletIndent = 16;
    const auto hang = [&](std::string_view page) {
      for (const TextSpan& span : spans(parsed(page), narrow)) {
        if (span.hang > 0.0F) {
          return span.hang;
        }
      }
      return 0.0F;
    };
    check(hang("- a") == 16.0F && hang("- [ ] a") == 28.0F && hang("  - a") == 44.0F, "a bullet's words start by its dot");
  }

} // namespace

int main() {
  behaviour();
  std::mt19937 random(20261223);
  for (int round = 0; round < 20000; ++round) {
    const auto page = randomPage(random);
    g_case = page;
    const auto lines = parsed(page);
    check(!lines.empty() && lines.back().next == page.size(), "lines do not cover the text");
    checkSpans(page, lines);
    checkEdits(page, lines, random);
    checkDrop(page, lines, random);
  }
  return 0;
}
