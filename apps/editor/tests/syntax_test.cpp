#include "syntax.h"

#include "core/deferred_call.h"

#include <poll.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace editor;

namespace {
  void check(bool ok, const std::string& what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what.c_str());
      std::exit(1);
    }
  }

  struct Span {
    std::string color, text;
  };

  std::vector<Span> spans(const std::string& markup) {
    constexpr std::string_view open = "<span foreground=\"#";
    constexpr std::string_view close = "</span>";
    std::vector<Span> out;
    for (auto at = markup.find(open); at != std::string::npos; at = markup.find(open, at)) {
      const auto color = at + open.size();
      const auto body = markup.find("\">", color);
      const auto end = markup.find(close, body);
      check(body != std::string::npos && end != std::string::npos, "well-formed span in " + markup);
      out.push_back({markup.substr(color, body - color), markup.substr(body + 2, end - body - 2)});
      at = end + close.size();
    }
    return out;
  }

  std::string colorOf(const std::vector<Span>& all, const std::string& needle, bool whole, const std::string& lang) {
    for (const auto& s : all)
      if (whole ? s.text == needle : s.text.find(needle) != std::string::npos) return s.color;
    check(false, lang + ": no coloured span for " + needle);
    return {};
  }

  void waitReady(bool& ready, const std::string& what) {
    while (!ready) {
      pollfd wake{DeferredCall::wakeFd(), POLLIN, 0};
      check(poll(&wake, 1, 10000) == 1, what + ": background parse finished");
      DeferredCall::drainWakeFd();
      for (auto& call : DeferredCall::takePending()) call();
    }
    ready = false;
  }

  std::string drawn(const std::string& lang, const std::string& code, bool fixedPitch) {
    bool ready = false;
    const auto markup = syntax(lang, fixedPitch, [&ready] { ready = true; });
    check(static_cast<bool>(markup), lang + ": grammar present");
    auto text = markup(code);
    while (text.empty()) {
      waitReady(ready, lang);
      text = markup(code);
      check(!text.empty(), lang + ": markup after ready");
    }
    return text;
  }

  // A page over the synchronous limit, so every change goes through the worker.
  std::string settled(const desk::text::DocumentInput::Markup& markup, bool& ready, const std::string& page) {
    markup(page);
    waitReady(ready, "settled page");
    return markup(page);
  }

  std::vector<Span> painted(const std::string& lang, const std::string& code) { return spans(drawn(lang, code, true)); }

  // Each token sits in a coloured span; every two tokens differ in colour.
  void distinct(const std::string& lang, const std::string& code, const std::vector<std::string>& tokens) {
    const auto all = painted(lang, code);
    std::vector<std::string> colors;
    for (const auto& token : tokens) colors.push_back(colorOf(all, token, false, lang));
    for (std::size_t a = 0; a < colors.size(); ++a)
      for (auto b = a + 1; b < colors.size(); ++b)
        check(colors[a] != colors[b], lang + ": " + tokens[a] + " and " + tokens[b] + " share a colour");
  }

  void colours(const std::string& lang, const std::string& code, const std::string& keyword) {
    distinct(lang, code, {keyword, "hello", "note"});
  }
}

int main() {
  {
    // Runs first, before any test compiles INI: with Markdown's own queries ready, a small page that injects a language
    // not yet compiled goes to the worker instead of compiling on the UI thread.
    bool ready = false;
    const auto markdown = syntax("Markdown", true, [&ready] { ready = true; });
    drawn("Markdown", "# Title\n\nSome *text*\n", true);
    check(markdown("```ini\n[section]\n```\n").empty(), "an injected language compiles on the worker, not in draw");
  }
  colours("C", "// note\nint main(void) {\n  const char* s = \"hello\";\n  return 0;\n}\n", "return");
  colours("C++", "// note\nclass A {\n  const char* s = \"hello\";\n};\n", "class");
  colours("Python", "# note\ndef f():\n    return \"hello\"\n", "def");
  colours("Rust", "// note\nfn main() {\n    let s = \"hello\";\n}\n", "fn");
  colours("Go", "// note\npackage main\nfunc f() string { return \"hello\" }\n", "func");
  colours("Shell", "# note\nif true; then echo \"hello\"; fi\n", "if");
  colours("JavaScript", "// note\nconst s = \"hello\";\n", "const");
  colours("TypeScript", "// note\nlet s: string = \"hello\";\n", "let");
  colours("TSX", "// note\nconst e = <div title=\"hello\" />;\n", "const");
  colours("Lua", "-- note\nlocal s = \"hello\"\n", "local");
  colours("CSS", "/* note */\na::after { content: \"hello\"; }\n", "content");
  colours("HTML", "<!-- note -->\n<a href=\"hello\">x</a>\n", "href");
  colours("TOML", "# note\nname = \"hello\"\n", "name");
  colours("YAML", "# note\nname: \"hello\"\n", "name");
  distinct("JSON", "{\"name\": \"hello\", \"size\": 42}\n", {"name", "hello", "42"});
  distinct("INI", "; note\n[section]\n", {"note", "section"});
  distinct("Makefile", "# note\nall: dep\n", {"note", "all"});
  distinct("Diff", "--- a\n+++ b\n@@ -1 +1 @@\n-old\n+new\n", {"old", "new"});
  distinct("Markdown", "# Title\n\nSome `hello` text\n", {"Title", "hello"});

  const auto constants = painted("C", "int x = FOO_BAR + lower;\n");
  colorOf(constants, "FOO_BAR", true, "C #match? constant");
  for (const auto& s : constants) check(s.text != "lower", "C: a lowercase name is not a constant");

  const auto go = painted("Go", "package main\nfunc run() int { return len(items) }\n");
  colorOf(go, "run", true, "Go function name over the identifier catch-all");
  colorOf(go, "len", true, "Go builtin call");

  const auto fence = painted("Markdown", "```sh\nmake all\n```\n");
  colorOf(fence, "```", false, "Markdown fence");
  for (const auto& s : fence) check(s.text.find("make all") == std::string::npos, "Markdown: a fence body draws plain");

  const std::string emphasis = "Some **bold** and *slanted* ~~gone~~ text\n";
  const auto mono = drawn("Markdown", emphasis, true);
  check(mono.find("weight=\"bold\"") != std::string::npos && mono.find("style=\"italic\"") != std::string::npos,
        "Markdown in a fixed-pitch font draws bold and italic: " + mono);
  const auto prose = drawn("Markdown", emphasis, false);
  check(prose.find("weight=") == std::string::npos && prose.find("style=") == std::string::npos,
        "Markdown in a proportional font keeps glyph advances (no bold or italic): " + prose);
  check(prose.find("strikethrough=\"true\"") != std::string::npos, "strikethrough keeps advances: " + prose);

  {
    std::string page;
    for (int i = 0; i < 60; ++i) page += "Paragraph " + std::to_string(i) + " with *emphasis* and `code` here.\n\n";
    bool ready = false;
    const auto markdown = syntax("Markdown", true, [&ready] { ready = true; });
    check(!spans(settled(markdown, ready, page)).empty(), "a long Markdown page is coloured");
    auto edited = page;
    edited.insert(edited.find("Paragraph 30") + 9, "X");
    const auto during = markdown(edited);
    check(spans(during).size() >= 60,"an edit keeps the page's colours while the worker paints it: " + during);
    waitReady(ready, "edited page");
    const auto after = markdown(edited);
    bool freshReady = false;
    const auto fresh = syntax("Markdown", true, [&freshReady] { freshReady = true; });
    check(after == settled(fresh, freshReady, edited), "an edit paints what a fresh full parse paints");
  }

  check(!syntax("Plain text", true, [] {}), "no markup for plain text");
  return 0;
}
