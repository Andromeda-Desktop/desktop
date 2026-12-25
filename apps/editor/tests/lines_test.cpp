#include "lines.h"

#include <cstdio>
#include <string>

using namespace editor;
using enum LineEdit;

namespace {
  int failures = 0;

  // `|` marks the caret; `<` the anchor and `>` the caret of a selection.
  struct Marked {
    std::string text;
    Selection view;
  };

  Marked parse(const std::string& marked) {
    Marked out;
    for (const char c : marked) {
      if (c == '|') out.view = {out.text.size(), out.text.size()};
      else if (c == '<') out.view.anchor = out.text.size();
      else if (c == '>') out.view.caret = out.text.size();
      else out.text += c;
    }
    return out;
  }

  std::string show(const std::string& text, Selection view) {
    std::string out;
    for (std::size_t i = 0; i <= text.size(); ++i) {
      if (view.anchor == view.caret && i == view.caret) out += '|';
      else if (i == view.anchor) out += '<';
      else if (i == view.caret) out += '>';
      if (i < text.size()) out += text[i];
    }
    return out;
  }

  // `want` empty: the edit changes nothing. Undo gives the text and the selection back.
  void expect(LineEdit edit, const std::string& from, const std::string& want, const char* what, const LineRule& rule = {}) {
    auto [text, view] = parse(from);
    desk::text::Document document(text);
    const bool changed = editLines(document, view, edit, rule);
    const auto got = changed ? show(document.text().read(), view) : std::string();
    bool undone = true;
    if (changed) undone = document.undo(view) && show(document.text().read(), view) == from;
    if (got != want || !undone) {
      std::fprintf(stderr, "FAIL: %s: got \"%s\" want \"%s\"%s\n", what, got.c_str(), want.c_str(),
                   undone ? "" : " (undo differs)");
      ++failures;
    }
  }
}

int main() {
  const LineRule slashes{.open = "// ", .close = {}, .indent = "  "}, hash{.open = "# ", .close = {}},
      html{.open = "[!-- ", .close = " --]"};

  expect(MoveDown, "a|aa\nbbb\nccc", "bbb\na|aa\nccc", "the caret moves with its line");
  expect(MoveDown, "bbb\na|aa\nccc", "bbb\nccc\na|aa", "down to the end of a file without a final newline");
  expect(MoveDown, "bbb\nccc\na|aa", "", "no move below the last line");
  expect(MoveUp, "bbb\nccc\na|aa", "bbb\na|aa\nccc", "up from the last line");
  expect(MoveUp, "|bbb\nccc", "", "no move above the first line");
  expect(MoveDown, "a<a\nb>b\ncc\ndd", "cc\na<a\nb>b\ndd", "every selected line moves");
  expect(MoveDown, "<aa\nbb\n>cc\ndd", "cc\n<aa\nbb\n>dd", "a line the selection only reaches stays");
  expect(MoveDown, "<aa\nbb\n>cc", "cc\n<aa\nbb>", "the selection ends with the file");
  expect(MoveUp, "aa\n>bb\nc<c", ">bb\nc<c\naa", "a selection made upwards keeps its direction");
  expect(MoveUp, "a\r\nb|", "b|\r\na", "Windows line endings stay");

  expect(Comment, "|bbb\naaa", "// |bbb\naaa", "comment", slashes);
  expect(Comment, "// |bbb\naaa", "|bbb\naaa", "and back", slashes);
  expect(Comment, "bb|b", "# bb|b", "the caret keeps its character", hash);
  expect(Comment, "# bb|b", "bb|b", "also when the marker goes", hash);
  expect(Comment, "|#x\r\n", "|x\r\n", "a marker written without its space", hash);
  expect(Comment, "b\na|aa\nc", "b\n[!-- a|aa --]\nc", "a block comment wraps the line", html);
  expect(Comment, "b\n[!-- aaa| --]\nc", "b\naaa|\nc", "and unwraps it", html);
  expect(Comment, "|x", "", "a language without comments leaves the line");
  expect(Comment, "    a|b", "    // a|b", "the marker goes to the indentation", slashes);
  expect(Comment, "    // a|b", "    a|b", "and is found there", slashes);
  expect(Comment, "<if\n\n  x\n>end", "<// if\n\n//   x\n>end", "every selected line, blank ones left out", slashes);
  expect(Comment, "<// if\n\n//   x\n>end", "<if\n\n  x\n>end", "back when all have it", slashes);
  expect(Comment, "<// if\n  x>", "<// // if\n//   x>", "one line without it: all get it", slashes);

  expect(Indent, "<a\n\nb>", "<  a\n\n  b>", "indent, blank lines left out", slashes);
  expect(Indent, "a|b", "  a|b", "indent the caret's line", slashes);
  expect(Outdent, "<    a\n b\nc>", "<  a\nb\nc>", "outdent takes one level at most", slashes);
  expect(Outdent, "\ta|b", "a|b", "outdent a tab in a file of spaces", slashes);
  expect(Outdent, "a|b", "", "nothing to take", slashes);

  expect(Duplicate, "a|b\nc", "ab\na|b\nc", "the caret goes to the copy");
  expect(Duplicate, "x\na|b", "x\nab\na|b", "the last line");
  expect(Duplicate, "<a\nb\n>c", "a\nb\n<a\nb\n>c", "every selected line");
  expect(Duplicate, "x\r\na|b", "x\r\nab\r\na|b", "with the file's own line ending");

  expect(Delete, "aa\nb|b\ncc", "aa\nc|c", "delete keeps the column");
  expect(Delete, "aa\nbbb|b\nc", "aa\nc|", "as far as the next line goes");
  expect(Delete, "aa\nb|b", "a|a", "the last line takes its line break along");
  expect(Delete, "a<a\nb>b\ncc", "c|c", "every selected line");
  expect(Delete, "a|a", "|", "the only line");
  expect(Delete, "ab|\n\xC3\xA9x", "\xC3\xA9|x", "never inside a character");
  expect(Delete, "a|\n\xC3\xA9x", "|\xC3\xA9x", "nor in the middle of one");

  expect(Join, "a|a  \n   bb\ncc", "aa| bb\ncc", "join with the next line");
  expect(Join, "a<a\nbb\nc>c\nd", "aa bb| cc\nd", "every selected line");
  expect(Join, "a|a\n\nb", "aa|\nb", "a blank line adds no space");
  expect(Join, "a|a", "", "nothing below");

  expect(Sort, "<b\nC\na>", "<a\nb\nC>", "sort without regard to case");
  expect(Sort, "x\n<b\na\n>c", "x\n<a\nb\n>c", "only the selected lines");
  expect(Sort, "b|\na", "", "a caret sorts nothing");
  expect(Sort, "<a\nb>", "", "already in order");

  const auto wide = parse("a<b\nc>d"), narrow = parse("a<b>\ncd"), reach = parse("<ab\n>cd");
  if (!severalLines(Snapshot(wide.text), wide.view) || severalLines(Snapshot(narrow.text), narrow.view) ||
      severalLines(Snapshot(reach.text), reach.view)) {
    std::fprintf(stderr, "FAIL: a selection of several lines\n");
    ++failures;
  }
  return failures ? 1 : 0;
}
