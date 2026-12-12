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

  void colours(const std::string& lang, const std::string& code, const std::string& keyword) {
    bool ready = false;
    const auto markup = syntax(lang, [&ready] { ready = true; });
    check(static_cast<bool>(markup), lang + ": grammar present");
    auto text = markup(code);
    while (text.empty()) {
      pollfd wake{DeferredCall::wakeFd(), POLLIN, 0};
      check(poll(&wake, 1, 10000) == 1, lang + ": background parse finished");
      DeferredCall::drainWakeFd();
      for (auto& call : DeferredCall::takePending()) call();
      check(ready, lang + ": ready callback ran");
      ready = false;
      text = markup(code);
      check(!text.empty(), lang + ": markup after ready");
    }
    const auto all = spans(text);
    const auto key = colorOf(all, keyword, true, lang);
    const auto str = colorOf(all, "hello", false, lang);
    const auto note = colorOf(all, "note", false, lang);
    check(key != str && key != note && str != note, lang + ": keyword, string and comment colours differ");
  }
}

int main() {
  colours("C", "// note\nint main(void) {\n  const char* s = \"hello\";\n  return 0;\n}\n", "return");
  colours("C++", "// note\nclass A {\n  const char* s = \"hello\";\n};\n", "class");
  colours("Python", "# note\ndef f():\n    return \"hello\"\n", "def");
  colours("Rust", "// note\nfn main() {\n    let s = \"hello\";\n}\n", "fn");
  check(!syntax("Go", [] {}), "no markup for a language outside the four");
  return 0;
}
