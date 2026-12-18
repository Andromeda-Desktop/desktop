#include "editorconfig.h"
#include "indentation.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <unistd.h>

using namespace editor;
namespace fs = std::filesystem;

namespace {
  int failures = 0;

  void expect(bool ok, const std::string& what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what.c_str());
      ++failures;
    }
  }

  bool globMatches(const std::string& glob, const std::string& path) {
    return parseEditorConfigFor("[" + glob + "]\nindent_size = 3\n", path).indentSize == 3;
  }

  void yes(const std::string& glob, const std::string& path) { expect(globMatches(glob, path), "[" + glob + "] matches " + path); }
  void no(const std::string& glob, const std::string& path) { expect(!globMatches(glob, path), "[" + glob + "] misses " + path); }

  void globs() {
    yes("*", "a.c");
    yes("*", "d/e/a.c");
    yes("*.py", "a.py");
    yes("*.py", "x/y/a.py");
    no("*.py", "a.pyc");
    no("*.py", "py");
    yes("Makefile", "src/Makefile");
    no("Makefile", "src/makefile");
    yes("/*.c", "a.c");
    no("/*.c", "d/a.c");
    yes("d/*.c", "d/a.c");
    no("d/*.c", "d/e/a.c");
    no("d/*.c", "a.c");
    yes("d/**.c", "d/e/f/a.c");
    yes("d/**.c", "d/a.c");
    yes("d/**/a.c", "d/e/a.c");
    yes("d/**/a.c", "d/e/f/a.c");
    no("d/**/a.c", "e/a.c");
    yes("d/**/a.c", "d/a.c");
    yes("**/test/*.py", "test/x.py");
    yes("**/test/*.py", "src/test/x.py");
    no("d/**/a.c", "da.c");
    yes("x/a**z", "x/a/b/z");
    yes("x/a**z", "x/az");
    yes("a*z", "abcz");
    no("d/a*z", "d/a/z");
    yes("a?c", "abc");
    no("a?c", "ac");
    no("a?c", "abbc");
    no("d/a?c", "d/a/c");
    yes("[abc].c", "b.c");
    no("[abc].c", "d.c");
    yes("[!abc].c", "d.c");
    no("[!abc].c", "a.c");
    yes("[a-c].c", "c.c");
    no("[a-c].c", "d.c");
    yes("[!a-c].c", "x.c");
    no("[!a-c].c", "b.c");
    yes("[0-9a-f]x", "bx");
    yes("[\\]]x", "]x");
    yes("[abc", "[abc");
    no("[abc", "a");
    yes("*.{js,ts}", "a.ts");
    yes("*.{js,ts}", "d/a.js");
    no("*.{js,ts}", "a.css");
    yes("{a,b{1,2}}.c", "a.c");
    yes("{a,b{1,2}}.c", "b2.c");
    no("{a,b{1,2}}.c", "b.c");
    no("{a,b{1,2}}.c", "b3.c");
    yes("{a,b}{1,2}", "b1");
    yes("{d/a,e/b}.c", "e/b.c");
    no("{d/a,e/b}.c", "a.c");
    yes("f{1..3}.c", "f2.c");
    yes("f{1..3}.c", "f3.c");
    no("f{1..3}.c", "f4.c");
    no("f{1..3}.c", "f0.c");
    yes("f{-2..2}.c", "f-1.c");
    yes("f{-2..2}.c", "f-2.c");
    yes("f{-2..2}.c", "f0.c");
    no("f{-2..2}.c", "f-3.c");
    no("f{-2..2}.c", "f3.c");
    yes("f{3..1}.c", "f2.c");
    yes("f{1..12}3", "f123");
    no("f{1..3}.c", "f.c");
    yes("{single}.c", "{single}.c");
    no("{single}.c", "single.c");
    yes("{a,b", "{a,b");
    yes("\\*.c", "*.c");
    no("\\*.c", "a.c");
    yes("a\\[b\\].c", "a[b].c");
    yes("\\{a,b\\}", "{a,b}");
    yes("a\\?", "a?");
    no("a\\?", "ab");
    yes("a,b", "a,b");
    yes("a}", "a}");
    yes("*a*a*a*a*b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab");
    no("*a*a*a*a*b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaac");
  }

  void parsing() {
    const auto both = parseEditorConfigFor("[*]\nindent_size = 2\n[*.c]\nindent_size = 4\nindent_style = tab\n", "a.c");
    expect(both.indentSize == 4 && both.style == IndentStyle::Tabs, "later section wins");
    const auto other = parseEditorConfigFor("[*]\nindent_size = 2\n[*.c]\nindent_size = 4\n", "a.h");
    expect(other.indentSize == 2, "earlier section stays for a file the later one misses");

    const auto unset = parseEditorConfigFor("[*]\nindent_size = 4\nindent_style = tab\n[*.md]\nindent_size = unset\n"
                                            "indent_style = UNSET\n",
                                            "a.md");
    expect(!unset.indentSize && !unset.style, "unset clears");

    const auto tab = parseEditorConfigFor("[*]\nindent_style = tab\nindent_size = tab\ntab_width = 6\n", "a");
    expect(tab.style == IndentStyle::Tabs && tab.indentSize == 6 && tab.tabWidth == 6, "indent_size = tab takes tab_width");
    const auto tabOnly = parseEditorConfigFor("[*]\nindent_size = tab\n", "a");
    expect(!tabOnly.indentSize && !tabOnly.tabWidth, "indent_size = tab without tab_width gives no size");
    const auto styleTab = parseEditorConfigFor("[*]\nindent_style = tab\ntab_width = 4\n", "a");
    expect(styleTab.indentSize == 4 && styleTab.tabWidth == 4, "tab style without indent_size takes tab_width");
    const auto widthDefault = parseEditorConfigFor("[*]\nindent_size = 3\n", "a");
    expect(widthDefault.indentSize == 3 && widthDefault.tabWidth == 3, "tab_width defaults to indent_size");
    const auto both2 = parseEditorConfigFor("[*]\nindent_size = 2\ntab_width = 8\n", "a");
    expect(both2.indentSize == 2 && both2.tabWidth == 8, "tab_width kept when set");
    const auto spaces = parseEditorConfigFor("[*]\nindent_style = space\n", "a");
    expect(spaces.style == IndentStyle::Spaces && !spaces.indentSize, "space style alone");

    const auto misc = parseEditorConfigFor("[*]\nend_of_line = CRLF\ninsert_final_newline = True\n"
                                           "trim_trailing_whitespace = false\n",
                                           "a");
    expect(misc.ending == LineEnding::Crlf && misc.finalNewline == true && misc.trimTrailing == false,
           "end_of_line, final newline, trim; values are case-insensitive");
    const auto cr = parseEditorConfigFor("[*]\nend_of_line = lf\n[*.x]\nend_of_line = cr\n", "a.x");
    expect(!cr.ending, "end_of_line = cr reads as unset and overrides lf");

    const auto messy = parseEditorConfigFor("# comment\n; other\nroot = true\nstray line\n[*\nindent_size = 9\n"
                                            "[*]\nINDENT_STYLE = TAB\nindent_size: 5\nindent_size = zero\ntab_width = 0\n"
                                            "end_of_line = mac\n  =  \nindent_size 3\n= 4\n\xEF\xBB\xBF",
                                            "a");
    expect(messy.style == IndentStyle::Tabs && !messy.indentSize && !messy.tabWidth && !messy.ending,
           "malformed lines and bad values are ignored; the key is case-insensitive");
    const auto afterBad = parseEditorConfigFor("[*]\nindent_size = 2\n[\nindent_size = 9\n", "a");
    expect(afterBad.indentSize == 2, "properties after a malformed header do not leak into the section before it");
    const auto bom = parseEditorConfigFor("\xEF\xBB\xBF[*]\nindent_size = 2\r\nindent_style = tab\r\n", "a");
    expect(bom.indentSize == 2 && bom.style == IndentStyle::Tabs, "BOM and CRLF lines");
    const auto header = parseEditorConfigFor("[*.{c,h}]\n indent_size = 7 \n", "a.h");
    expect(header.indentSize == 7, "trimmed value");
    const auto preamble = parseEditorConfigFor("indent_size = 9\n[*]\nindent_style = tab\n", "a");
    expect(!preamble.indentSize, "properties before a section apply to nothing");
    const auto limit = parseEditorConfigFor("[*]\nindent_size = 65\n", "a");
    expect(!limit.indentSize, "an indent size over 64 is ignored");
  }

  void write(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
  }

  void walks(const fs::path& base) {
    write(base / ".editorconfig", "root = true\n[*]\nindent_style = tab\nindent_size = 8\n");
    fs::create_directories(base / "a" / "b");
    write(base / "a" / ".editorconfig", "root = true\n[*]\nindent_size = 2\n");
    fs::create_directories(base / "c" / "d");
    write(base / "c" / ".editorconfig", "[*]\nindent_size = 3\n");
    write(base / "c" / "d" / ".editorconfig", "[*.go]\ntab_width = 5\n[*.rs]\nindent_size = 1\n");

    const auto rooted = editorConfigFor(base / "a" / "b" / "x.c");
    expect(!rooted.style && rooted.indentSize == 2, "root = true stops the walk");
    const auto near = editorConfigFor(base / "c" / "d" / "x.c");
    expect(near.style == IndentStyle::Tabs && near.indentSize == 3, "a nearer file wins, farther ones fill the rest");
    const auto nearest = editorConfigFor(base / "c" / "d" / "x.rs");
    expect(nearest.indentSize == 1 && nearest.style == IndentStyle::Tabs, "the nearest file's section wins");
    const auto sub = editorConfigFor(base / "c" / "d" / "x.go");
    expect(sub.tabWidth == 5 && sub.indentSize == 3, "properties merge across files");
    const auto top = editorConfigFor(base / "x.c");
    expect(top.style == IndentStyle::Tabs && top.indentSize == 8, "the top file applies to its own folder");

    fs::create_directories(base / "p" / "q");
    write(base / "p" / ".editorconfig", "[q/*.c]\nindent_size = 6\n[*.c]\nindent_style = space\n");
    const auto anchored = editorConfigFor(base / "p" / "q" / "x.c");
    expect(anchored.indentSize == 6 && anchored.style == IndentStyle::Spaces, "a glob with a slash is relative to its folder");
    const auto missed = editorConfigFor(base / "p" / "x.c");
    expect(missed.indentSize == 8 && missed.style == IndentStyle::Spaces, "an anchored glob misses another folder");

    fs::create_directories(base / "big");
    std::string big = "[*]\nindent_size = 2\n";
    while (big.size() < 70 * 1024) {
      big += "# padding padding padding padding padding\n";
    }
    big += "[*]\nindent_size = 7\n";
    write(base / "big" / ".editorconfig", big);
    expect(editorConfigFor(base / "big" / "x.c").indentSize == 2, "only the first 64 KB of an .editorconfig is read");

    fs::create_directories(base / "real" / "sub");
    write(base / "real" / ".editorconfig", "root = true\n[*]\nindent_size = 4\n");
    std::error_code ec;
    fs::create_directory_symlink(base / "real", base / "link", ec);
    expect(!ec, "symlink created");
    expect(editorConfigFor(base / "link" / "sub" / "x.c").indentSize == 4, "a symlinked folder is walked by its real path");
    fs::create_directory_symlink(base / "real", base / "real" / "sub" / "loop", ec);
    expect(editorConfigFor(base / "real" / "sub" / "loop" / "sub" / "loop" / "sub" / "x.c").indentSize == 4,
           "a symlink loop resolves");

    expect(editorConfigFor(base / "no-such-folder" / "x.c") == EditorConfig{}, "a missing folder gives nothing");

    fs::create_directories(base / "cache");
    const fs::path cached = base / "cache" / ".editorconfig";
    write(cached, "[*]\nindent_size = 2\n");
    expect(editorConfigFor(base / "cache" / "x").indentSize == 2, "cache first read");
    const auto first = fs::last_write_time(cached);
    write(cached, "[*]\nindent_size = 4\n");
    fs::last_write_time(cached, first + std::chrono::seconds(10));
    expect(editorConfigFor(base / "cache" / "x").indentSize == 4, "a changed mtime reparses");
    write(cached, "[*]\nindent_size = 6\n# longer\n");
    fs::last_write_time(cached, first + std::chrono::seconds(10));
    expect(editorConfigFor(base / "cache" / "x").indentSize == 6, "a changed size reparses");

    fs::create_directories(base / "dirs" / ".editorconfig");
    write(base / "dirs" / "x.c", "");
    expect(editorConfigFor(base / "dirs" / "x.c").indentSize == 8, "an .editorconfig that is a folder is skipped");
  }

  std::string lines(int count, const std::string& indent, int steps = 1) {
    std::string out = "start\n";
    for (int i = 0; i < count; ++i) {
      for (int s = 0; s <= i % steps; ++s) {
        out += indent;
      }
      out += "line\n";
    }
    return out;
  }

  void detection() {
    const auto go = detectIndent("package main\nfunc f() {\n\tx := 1\n\tif x {\n\t\ty()\n\t}\n\treturn\n}\n");
    expect(go && go->style == IndentStyle::Tabs && go->width <= 0, "tab file");
    const auto python = detectIndent("class A:\n    def f(self):\n        x = 1\n        if x:\n            y()\n    def g(self):\n"
                                     "        pass\n");
    expect(python && python->style == IndentStyle::Spaces && python->width == 4, "4-space python");
    const auto yaml = detectIndent("a:\n  b:\n    c: 1\n    d: 2\n  e:\n    - x\n    - y\nf:\n  g: 1\n");
    expect(yaml && yaml->style == IndentStyle::Spaces && yaml->width == 2, "2-space yaml");
    const auto eight = detectIndent("void f()\n{\n        a();\n        if (b) {\n                c();\n        }\n        d();\n}\n");
    expect(eight && eight->style == IndentStyle::Spaces && eight->width == 8, "8-space file");
    const auto flat = detectIndent("f()\n    a\n    b\n    c\n    d\n");
    expect(flat && flat->width == 4, "a flat 4-space block");
    const auto fours = detectIndent("a\n    b\n        c\n            d\n                e\n    f\n        g\n");
    expect(fours && fours->width == 4, "deltas of 4 do not read as 2");
    const auto comment = detectIndent("/**\n * Doc\n *\n */\nvoid f() {\n    a();\n    /*\n     * more\n     */\n"
                                      "    if (x) {\n        b();\n    }\n}\n");
    expect(comment && comment->style == IndentStyle::Spaces && comment->width == 4, "block comment lines are skipped");
    expect(!detectIndent("a\n  b\n  c\n"), "fewer than 4 indented lines");
    expect(!detectIndent("a\n\tb\n\tc\n\n\n\td\n"), "three tab lines and blanks");
    expect(!detectIndent(""), "empty text");
    expect(!detectIndent("a\n b\n c\n d\n e\n"), "single spaces are not indentation");
    expect(!detectIndent("a\n   b\n   c\n   d\n   e\n"), "a step of 3 is undecided");
    const auto mixed = detectIndent("a\n\tb\n\tc\n    d\n\te\n\tf\n");
    expect(mixed && mixed->style == IndentStyle::Tabs, "mostly tabs");
    const auto crlf = detectIndent("a:\r\n  b:\r\n    c\r\n    d\r\n  e\r\n");
    expect(crlf && crlf->width == 2, "CRLF lines");
    const auto big = detectIndent(lines(20000, "  ", 3));
    expect(big && big->width == 2, "a large head is cut at 64 KB");
  }

  EditorSettings defaults() { return EditorSettings{}; }

  void resolving() {
    const std::optional<IndentRule> pick = IndentRule{IndentStyle::Spaces, 3};
    EditorConfig ec;
    ec.style = IndentStyle::Tabs;
    ec.indentSize = 8;
    ec.tabWidth = 8;
    const std::optional<IndentRule> detected = IndentRule{IndentStyle::Spaces, 2};

    auto r = resolveIndent(defaults(), "Go", pick, ec, detected);
    expect(r.source == ResolvedIndent::Source::Document && r.style == IndentStyle::Spaces && r.width == 3 && r.tabWidth == 3,
           "the document pick wins");
    r = resolveIndent(defaults(), "Go", std::nullopt, ec, detected);
    expect(r.source == ResolvedIndent::Source::EditorConfig && r.style == IndentStyle::Tabs && r.width == 8 &&
               r.tabWidth == 8,
           "editorconfig wins over the file");
    r = resolveIndent(defaults(), "Go", std::nullopt, EditorConfig{}, detected);
    expect(r.source == ResolvedIndent::Source::File && r.style == IndentStyle::Spaces && r.width == 2, "the file wins over the language");
    r = resolveIndent(defaults(), "Go", std::nullopt, EditorConfig{}, std::nullopt);
    expect(r.source == ResolvedIndent::Source::Language && r.style == IndentStyle::Tabs && r.width == 4, "the language rule");
    r = resolveIndent(defaults(), "Rust", std::nullopt, EditorConfig{}, std::nullopt);
    expect(r.source == ResolvedIndent::Source::Default && r.style == IndentStyle::Spaces && r.width == 4 && r.tabWidth == 4,
           "the default");

    r = resolveIndent(defaults(), "Go", std::nullopt, EditorConfig{}, IndentRule{IndentStyle::Tabs, 0});
    expect(r.source == ResolvedIndent::Source::File && r.style == IndentStyle::Tabs && r.width == 4 && r.tabWidth == 4,
           "a tab-indented Go file opens as tabs of 4");
    r = resolveIndent(defaults(), "Rust", std::nullopt, EditorConfig{}, IndentRule{IndentStyle::Tabs, 0});
    expect(r.source == ResolvedIndent::Source::File && r.style == IndentStyle::Tabs && r.width == 4,
           "a tab file in a language without a rule takes the default width");
    EditorSettings wide = defaults();
    wide.indentWidth = 6;
    r = resolveIndent(wide, "Rust", std::nullopt, EditorConfig{}, IndentRule{IndentStyle::Tabs, 0});
    expect(r.width == 6, "the default width fills a tab file");

    EditorSettings off = defaults();
    off.matchFile = false;
    r = resolveIndent(off, "Go", std::nullopt, EditorConfig{}, detected);
    expect(r.source == ResolvedIndent::Source::Language && r.style == IndentStyle::Tabs, "match each file off ignores detection");
    r = resolveIndent(off, "Go", std::nullopt, ec, detected);
    expect(r.source == ResolvedIndent::Source::EditorConfig, "match each file off keeps editorconfig");

    off = defaults();
    off.editorconfig = false;
    r = resolveIndent(off, "Go", std::nullopt, ec, detected);
    expect(r.source == ResolvedIndent::Source::File && r.style == IndentStyle::Spaces && r.width == 2 && r.tabWidth == 2,
           "editorconfig off ignores the file, including tab_width");

    EditorConfig onlySize;
    onlySize.indentSize = 3;
    onlySize.tabWidth = 3;
    r = resolveIndent(defaults(), "Go", std::nullopt, onlySize, std::nullopt);
    expect(r.source == ResolvedIndent::Source::EditorConfig && r.style == IndentStyle::Tabs && r.width == 3,
           "editorconfig with only a size takes the style from the language");
    EditorConfig onlyStyle;
    onlyStyle.style = IndentStyle::Tabs;
    r = resolveIndent(defaults(), "Python", std::nullopt, onlyStyle, detected);
    expect(r.source == ResolvedIndent::Source::EditorConfig && r.style == IndentStyle::Tabs && r.width == 2,
           "editorconfig with only a style takes the width from the next link");
    EditorConfig onlyTab;
    onlyTab.tabWidth = 3;
    r = resolveIndent(defaults(), "Go", std::nullopt, onlyTab, std::nullopt);
    expect(r.source == ResolvedIndent::Source::Language && r.width == 4 && r.tabWidth == 3,
           "tab_width alone is not a source but sets the tab display width");
    r = resolveIndent(defaults(), "Go", IndentRule{IndentStyle::Tabs, 5}, onlyTab, std::nullopt);
    expect(r.source == ResolvedIndent::Source::Document && r.width == 5 && r.tabWidth == 5,
           "a document pick keeps its own tab display width");
  }
}

int main() {
  globs();
  parsing();
  const fs::path base = fs::temp_directory_path() / ("editor-indentation-test-" + std::to_string(::getpid()));
  std::error_code ec;
  fs::remove_all(base, ec);
  fs::create_directories(base);
  walks(base);
  fs::remove_all(base, ec);
  detection();
  resolving();
  if (failures != 0) {
    std::fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  return 0;
}
