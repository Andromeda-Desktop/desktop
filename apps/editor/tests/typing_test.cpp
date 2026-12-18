#include "typing.h"

#include <cstdio>
#include <string>

using namespace editor;

namespace {
  int failures = 0;

  struct Case {
    TypingKey key = TypingKey::Text;
    std::string typed, before, selected, after;
  };

  // The line as the edit leaves it: `|` at the caret, or `<` and `>` around a selection; "plain" when the key keeps its
  // own effect.
  std::string run(const Case& c, const TypingRule& rule) {
    const auto edit = typingEdit(c.key, c.typed, {c.before, c.selected, c.after}, rule);
    if (!edit) return "plain";
    std::string out = c.before.substr(0, c.before.size() - edit->eraseBefore);
    const auto at = out.size();
    out += edit->text + c.after.substr(edit->eraseAfter);
    const auto anchor = at + edit->anchor, caret = at + edit->caret;
    std::string marked;
    for (std::size_t i = 0; i <= out.size(); ++i) {
      if (anchor == caret && i == caret) marked += '|';
      else if (i == anchor) marked += '<';
      else if (i == caret) marked += '>';
      if (i < out.size()) marked += out[i];
    }
    return marked;
  }

  void expect(const Case& c, const TypingRule& rule, const std::string& want, const char* what) {
    const auto got = run(c, rule);
    if (got != want) {
      std::fprintf(stderr, "FAIL: %s: got \"%s\" want \"%s\"\n", what, got.c_str(), want.c_str());
      ++failures;
    }
  }

  Case enter(std::string before, std::string after = {}, std::string selected = {}) {
    return {TypingKey::Enter, {}, std::move(before), std::move(selected), std::move(after)};
  }
  Case type(std::string typed, std::string before = {}, std::string after = {}, std::string selected = {}) {
    return {TypingKey::Text, std::move(typed), std::move(before), std::move(selected), std::move(after)};
  }
  Case backspace(std::string before, std::string after = {}, std::string selected = {}) {
    return {TypingKey::Backspace, {}, std::move(before), std::move(selected), std::move(after)};
  }

  void enterKey() {
    const TypingRule spaces, tabs{.style = IndentStyle::Tabs}, two{.width = 2};
    TypingRule off;
    off.indentNewLines = false;
    expect(enter("  foo"), spaces, "  foo\n  |", "Enter keeps the leading spaces");
    expect(enter("\t\tfoo", "bar"), spaces, "\t\tfoo\n\t\t|bar", "Enter keeps leading tabs and splits the line");
    expect(enter("foo"), spaces, "plain", "an unindented line needs no edit");
    expect(enter(""), spaces, "plain", "an empty line needs no edit");
    expect(enter("   "), spaces, "   \n   |", "Enter on a blank indented line keeps the indent");
    expect(enter("  ab", "cd"), spaces, "  ab\n  |cd", "Enter in the middle keeps the indent");
    expect(enter(" "), spaces, " \n |", "the indent stops at the caret");
    expect(enter("if (x) {"), spaces, "if (x) {\n    |", "an opener adds four spaces");
    expect(enter("if (x) {"), two, "if (x) {\n  |", "the unit follows the width");
    expect(enter("if (x) {"), tabs, "if (x) {\n\t|", "the unit is a tab for a tab file");
    expect(enter("\tif {"), tabs, "\tif {\n\t\t|", "an opener adds a tab to the tab indent");
    expect(enter("  a("), spaces, "  a(\n      |", "( opens");
    expect(enter("a["), spaces, "a[\n    |", "[ opens");
    expect(enter("{  "), spaces, "{  \n    |", "trailing blanks do not hide the opener");
    expect(enter("a, b"), spaces, "plain", "a comma opens nothing");
    expect(enter("}"), spaces, "plain", "a closer opens nothing");
    expect(enter("{", "}"), spaces, "{\n    |\n}", "Enter between a pair puts the closer on its own line");
    expect(enter("  {", "}"), spaces, "  {\n      |\n  }", "the closer takes the outer indent");
    expect(enter("\t[", "]x"), tabs, "\t[\n\t\t|\n\t]x", "any bracket pair splits");
    expect(enter("(", "]"), spaces, "(\n    |]", "a mismatched closer does not split");
    expect(enter("{ ", "}"), spaces, "{ \n    |}", "a blank between the pair is not a pair");
    expect(enter("  a", "b", "xx"), spaces, "  a\n  |b", "Enter replaces the selection");
    expect(enter("{", "}", "xx"), spaces, "{\n    |\n}", "Enter over a selection between brackets splits them");
    expect(enter("  foo"), off, "plain", "off: Enter keeps its plain effect");
    expect(enter("{", "}"), off, "plain", "off: no split");
    TypingRule noPairs;
    noPairs.closePairs = false;
    expect(enter("{", "}"), noPairs, "{\n    |\n}", "Enter does not depend on closing pairs");
  }

  void typedOpener() {
    const TypingRule on;
    TypingRule off;
    off.closePairs = false;
    expect(type("("), on, "(|)", "( closes");
    expect(type("["), on, "[|]", "[ closes");
    expect(type("{"), on, "{|}", "{ closes");
    expect(type("\""), on, "\"|\"", "\" closes");
    expect(type("'"), on, "'|'", "' closes");
    expect(type("`"), on, "`|`", "` closes");
    expect(type("(", "f"), on, "f(|)", "( closes after a word");
    expect(type("(", "f", " x"), on, "f(|) x", "( closes before a blank");
    expect(type("(", "f(", ")"), on, "f((|))", "( closes before a closer");
    expect(type("{", "x = ", "\n"), on, "x = {|}\n", "{ closes before a line end");
    expect(type("(", "f", "x"), on, "plain", "( stays alone before a word");
    expect(type("(", "", "\""), on, "plain", "( stays alone before a quote");
    expect(type("\"", "x = "), on, "x = \"|\"", "\" closes after a space");
    expect(type("\"", "f(", ")"), on, "f(\"|\")", "\" closes after an opener");
    expect(type("'", "don"), on, "plain", "' after a word is an apostrophe");
    expect(type("'", "x_"), on, "plain", "' after an underscore is not a quote");
    expect(type("\"", "caf\xc3\xa9"), on, "plain", "a quote after a non-ASCII letter is not a quote");
    expect(type("\"", "\""), on, "plain", "a third quote does not close");
    expect(type("\"", "a", " b"), on, "plain", "a quote after a word stays alone");
    expect(type("\"", "x = ", "y"), on, "plain", "a quote before a word stays alone");
    expect(type("a", "x"), on, "plain", "a letter is plain");
    expect(type(")", "x"), on, "plain", "a closer with nothing to step over is plain");
    expect(type("("), off, "plain", "off: ( is plain");
    expect(type("\""), off, "plain", "off: \" is plain");
  }

  void stepOver() {
    const TypingRule on;
    TypingRule off;
    off.closePairs = false;
    expect(type(")", "f(", ")"), on, "f()|", "the closer steps over");
    expect(type("]", "[", "]"), on, "[]|", "] steps over");
    expect(type("}", "{", "}x"), on, "{}|x", "} steps over");
    expect(type("\"", "\"a", "\""), on, "\"a\"|", "a closing quote steps over");
    expect(type("'", "'a", "'"), on, "'a'|", "a closing ' steps over");
    expect(type("`", "`a", "`b"), on, "`a`|b", "a closing ` steps over");
    expect(type(")", "(a", " )"), on, "plain", "a closer that is not next types");
    expect(type(")", "(a", "]"), on, "plain", "another closer is not stepped over");
    expect(type(")", "f(", ")"), off, "plain", "off: no step over");
  }

  void wrapSelection() {
    const TypingRule on;
    TypingRule off;
    off.closePairs = false;
    expect(type("(", "x ", " y", "abc"), on, "x (<abc>) y", "( wraps the selection");
    expect(type("[", "", "", "a b"), on, "[<a b>]", "[ wraps");
    expect(type("{", "", "", "a"), on, "{<a>}", "{ wraps");
    expect(type("\"", "x = ", "", "abc"), on, "x = \"<abc>\"", "\" wraps");
    expect(type("'", "", "", "abc"), on, "'<abc>'", "' wraps");
    expect(type("`", "", "", "abc"), on, "`<abc>`", "` wraps");
    expect(type("'", "don", "", "abc"), on, "don'<abc>'", "a quote wraps even after a word");
    expect(type("(", "", "x", "\xc3\xa9"), on, "(<\xc3\xa9>)x", "a multi-byte selection wraps whole");
    expect(type(")", "", "", "abc"), on, "plain", "a closer over a selection types normally");
    expect(type("a", "", "", "abc"), on, "plain", "a letter over a selection types normally");
    expect(type("(", "", "", "abc"), off, "plain", "off: no wrap");
  }

  void backspacePair() {
    const TypingRule on;
    TypingRule off;
    off.closePairs = false;
    expect(backspace("(", ")"), on, "|", "Backspace removes ()");
    expect(backspace("f[", "]x"), on, "f|x", "Backspace removes []");
    expect(backspace("{", "}"), on, "|", "Backspace removes {}");
    expect(backspace("\"", "\""), on, "|", "Backspace removes \"\"");
    expect(backspace("'", "'"), on, "|", "Backspace removes ''");
    expect(backspace("`", "`"), on, "|", "Backspace removes ``");
    expect(backspace("(", "]"), on, "plain", "mismatched brackets are not a pair");
    expect(backspace("\"", "'"), on, "plain", "mismatched quotes are not a pair");
    expect(backspace("(a", ")"), on, "plain", "a pair with text between is not empty");
    expect(backspace("(", " )"), on, "plain", "a blank between is not empty");
    expect(backspace("(", ""), on, "plain", "an opener with nothing after");
    expect(backspace("", ")"), on, "plain", "a closer with nothing before");
    expect(backspace("(", ")", "x"), on, "plain", "a selection is deleted plainly");
    expect(backspace("(", ")"), off, "plain", "off: Backspace is plain");
    expect(backspace("\xc3\xa9", ")"), on, "plain", "a multi-byte character is not an opener");
  }

  void other() {
    const TypingRule on;
    expect(type("(("), on, "plain", "more than one character is not a key");
    expect(type(""), on, "plain", "an empty commit is not a key");
  }
}

int main() {
  enterKey();
  typedOpener();
  stepOver();
  wrapSelection();
  backspacePair();
  other();
  if (failures) {
    std::fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  return 0;
}
