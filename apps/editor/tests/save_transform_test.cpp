#include "save_transform.h"

#include <cstdio>
#include <cstdlib>
#include <string>

using namespace editor;
using desk::text::Document;
using desk::text::Selection;

namespace {
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      std::exit(1);
    }
  }

  constexpr SaveOptions kTrim{true, false}, kNewline{false, true}, kBoth{true, true};

  std::string run(std::string text, SaveOptions options, Selection* view = nullptr) {
    Document document(text);
    Selection scratch{};
    const auto edits = saveEdits(text, options);
    if (!edits.empty()) check(applyEdits(document, edits, view ? *view : scratch), "edits apply");
    return document.text().read();
  }

  void trim() {
    check(run("a  \nb\t\n  \n c \t ", kTrim) == "a\nb\n\n c", "trailing spaces and tabs go from every line, the last included");
    check(run("a b\n\tc\n", kTrim) == "a b\n\tc\n", "inner and leading whitespace stay");
    check(run("clean\n", kTrim) == "clean\n" && saveEdits("clean\n", kTrim).empty(), "clean text has no edits");
    check(run("你好 \n", kTrim) == "你好\n", "multibyte text");
    check(run("", kTrim) == "", "empty text");
    check(run("   ", kTrim) == "", "only whitespace");
    check(run("a \r\nb\t\rc \n", kTrim) == "a\r\nb\rc\n", "a kept CR ends a line in a file of mixed endings");
  }

  void newline() {
    check(run("a", kNewline) == "a\n", "a missing final newline is added");
    check(run("a\n", kNewline) == "a\n" && saveEdits("a\n", kNewline).empty(), "an ending text is unchanged");
    check(run("a\n\n", kNewline) == "a\n\n", "blank lines at the end are not collapsed");
    check(run("", kNewline) == "" && saveEdits("", kNewline).empty(), "empty text stays empty");
    check(run("a  ", kNewline) == "a  \n", "without trimming the whitespace stays");
    check(run("a\r", kNewline) == "a\r" && run("a \r", kBoth) == "a\r", "a final CR is a final newline");
    const auto tail = saveEdits("\n", kNewline, 10);
    check(tail.empty(), "a window ending in a newline needs nothing");
    const auto added = saveEdits("a", kNewline, 10);
    check(added.size() == 1 && added[0] == TextEdit{11, 11, "\n"}, "a window edit is placed at the buffer offset");
  }

  void both() {
    check(run("a  ", kBoth) == "a\n", "trim and newline meet at the end of the last line");
    check(run("a \nb  ", kBoth) == "a\nb\n", "several lines");
    check(run("a\n  ", kBoth) == "a\n", "whitespace after the last newline goes without a second newline");
    check(run("  ", kBoth) == "", "whitespace only becomes empty");
    check(run("a\n", kBoth) == "a\n", "already final");
    check(run("a ", kBoth) == "a\n" && run("a", kBoth) == "a\n", "short cases");
  }

  void history() {
    Document document("a  \nb");
    Selection view{5, 5};
    const auto edits = saveEdits(document.text().read(), kBoth);
    check(applyEdits(document, edits, view), "apply");
    check(document.text().read() == "a\nb\n", "transformed");
    Selection restored{};
    check(document.undo(restored) && document.text().read() == "a  \nb", "one undo restores the whole transform");
    check(restored == Selection{5, 5}, "undo restores the caret from before the transform");
    check(!document.undo(restored), "the transform is a single undo step");
  }

  void carets() {
    Selection caret{3, 3};
    run("a  \nb", kTrim, &caret);
    check(caret == Selection{1, 1}, "a caret in trailing whitespace lands at the line end");
    Selection later{5, 5};
    run("a  \nb", kTrim, &later);
    check(later == Selection{3, 3}, "a caret after the trimmed text shifts back");
    Selection range{0, 5};
    run("a  \nb", kTrim, &range);
    check(range == Selection{0, 3}, "a selection keeps its ends");
    Selection end{1, 1};
    run("a", kNewline, &end);
    check(end == Selection{1, 1}, "a caret at the end stays before the added newline");
    Selection tailCaret{3, 3};
    run("a  ", kBoth, &tailCaret);
    check(tailCaret == Selection{1, 1}, "a caret in the last line's whitespace stays before the newline");
    check(mapOffset({}, 7) == 7, "no edits keep positions");
  }
}

namespace {
  void project() {
    EditorSettings settings;
    settings.trimTrailing = false;
    settings.finalNewline = true;
    EditorConfig config;
    config.trimTrailing = true;
    config.finalNewline = false;
    const auto both = saveOptions(settings, config);
    check(both.trimTrailing && !both.finalNewline, ".editorconfig decides the transforms it names");
    check(saveOptions(settings, {}).finalNewline && !saveOptions(settings, {}).trimTrailing,
          "settings decide what .editorconfig leaves out");
    settings.editorconfig = false;
    const auto off = saveOptions(settings, config);
    check(!off.trimTrailing && off.finalNewline, "with .editorconfig off the settings decide");
  }
}

int main() {
  project();
  trim();
  newline();
  both();
  history();
  carets();
}
