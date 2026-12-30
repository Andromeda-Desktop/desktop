#include "link_finder.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <span>
#include <string>
#include <vector>
#include <unistd.h>

namespace {
  int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

  struct Piece {
    std::u32string text;
    std::string uri; // expected link for every column of text; empty: no link
  };

  std::u32string wide(const std::string& s) { return {s.begin(), s.end()}; }
} // namespace

// Random rows of words, URLs, existing and missing paths with :line:col suffixes, punctuation and wide characters.
// Every column must yield exactly the link of the piece it lies in.
TEST_MAIN(link_finder) {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / ("link-finder-" + std::to_string(::getpid()));
  fs::create_directories(dir / "src");
  std::ofstream(dir / "src" / "main.cpp") << "x";
  fs::create_directories(dir / "build");
  std::ofstream(dir / "build" / "output.log") << "x";
  const std::string cwd = dir.string();
  const std::string mainUri = "file://" + cwd + "/src/main.cpp";

  const std::vector<Piece> pieces = {
      {U"hello", ""},
      {U"src/main.cpp", mainUri},
      {U"src/main.cpp:42", mainUri},
      {U"src/main.cpp:42:7", mainUri},
      {U"src/main.cpp:42-50", mainUri},
      {U"src/main.cpp:L42", mainUri},
      {U"src/main.cpp#L42", mainUri},
      {U"src/main.cpp#L42-L50", mainUri},
      {U"src/main.cpp#L42C7", mainUri},
      {U"src/main.cpp:42-", ""},
      {U"src/main.cpp#42", ""},
      {wide(cwd) + U"/src/main.cpp", mainUri},
      {wide(cwd) + U"/src", "file://" + cwd + "/src"},
      {U"src/missing.cpp:3", ""},
      {U"https://example.org/a?b=1#c", "https://example.org/a?b=1#c"},
      {U"http://x.y/z", "http://x.y/z"},
      {U"ftp://x.y/z", ""},
      {U"v1.2:3", ""},
      {std::u32string(U"中\0", 2), ""}, // a wide character and its spacer
  };
  const std::vector<std::u32string> gaps = {U" ", U"  ", U" (", U") ", U", ", U" \"", U"\" ", U": "};

  std::mt19937 rng(12345);
  for (int round = 0; round < 2000; ++round) {
    std::u32string row;
    std::vector<std::string> expected;
    const int count = 1 + static_cast<int>(rng() % 5);
    for (int i = 0; i < count; ++i) {
      const std::u32string& gap = gaps[rng() % gaps.size()];
      row += gap;
      expected.insert(expected.end(), gap.size(), "");
      const Piece& p = pieces[rng() % pieces.size()];
      row += p.text;
      expected.insert(expected.end(), p.text.size(), p.uri);
    }
    // The terminal wraps the line at a random width: every cell still yields its piece's link, spread over rows.
    const int width = round % 2 == 0 ? static_cast<int>(row.size()) : 5 + static_cast<int>(rng() % 30);
    std::vector<term::LinkRow> rows;
    for (std::size_t at = 0; at < row.size(); at += static_cast<std::size_t>(width)) {
      const std::size_t n = std::min<std::size_t>(static_cast<std::size_t>(width), row.size() - at);
      rows.push_back({.cells = std::span<const char32_t>(row).subspan(at, n), .wraps = at + n < row.size()});
    }
    for (int col = 0; col < static_cast<int>(row.size()); ++col) {
      const auto link = term::findLink(rows, col / width, col % width, cwd);
      const std::string got = link ? link->uri : "";
      if (got != expected[static_cast<std::size_t>(col)]) {
        std::fprintf(stderr, "round %d col %d width %d: got '%s' want '%s'\n", round, col, width, got.c_str(),
                     expected[static_cast<std::size_t>(col)].c_str());
        ++failures;
        break;
      }
      if (link) {
        bool covers = false;
        for (const term::RowSpan& span : link->spans) {
          for (int c = span.start; c < span.end; ++c) {
            const int flat = span.row * width + c;
            CHECK(expected[static_cast<std::size_t>(flat)] == got);
            covers = covers || flat == col;
          }
        }
        CHECK(covers);
      }
    }
    if (failures > 0) {
      break;
    }
  }

  // rows of text, each ending its line unless listed in `wrapped`.
  const auto find = [&](std::vector<std::u32string> texts, int row, int col, std::vector<int> wrapped = {},
                        const std::string& in = "") {
    static std::vector<std::u32string> keep;
    keep = std::move(texts);
    std::vector<term::LinkRow> rows;
    for (std::size_t r = 0; r < keep.size(); ++r) {
      rows.push_back({.cells = keep[r], .wraps = std::ranges::find(wrapped, static_cast<int>(r)) != wrapped.end()});
    }
    return term::findLink(rows, row, col, in.empty() ? cwd : in);
  };
  using Spans = std::vector<term::RowSpan>;

  CHECK(!term::findLink(std::vector{term::LinkRow{.cells = std::u32string_view(U"src/main.cpp")}}, 0, 0, "").has_value());

  // A program that wraps its own output broke the path at its line end; the indented rest starts the next line.
  for (const auto& [row, col] : {std::pair{0, 11}, std::pair{1, 3}, std::pair{1, 10}}) {
    const auto link = find({U"  edited src/ma", U"  in.cpp:12 done"}, row, col);
    CHECK(link && link->uri == mainUri && link->spans == (Spans{{0, 9, 15}, {1, 2, 11}}));
  }
  CHECK(!find({U"  edited src/ma", U"  in.cpp:12 done"}, 1, 13).has_value());
  {
    const auto link = find({U"see src", U"  /mai", U"  n.cpp"}, 1, 3);
    CHECK(link && link->uri == mainUri && link->spans == (Spans{{0, 4, 7}, {1, 2, 6}, {2, 2, 7}}));
  }
  {
    const auto link = find({U"see src/ma", U"in.cpp."}, 1, 2);
    CHECK(link && link->uri == mainUri && link->spans == (Spans{{0, 4, 10}, {1, 0, 6}}));
  }
  // A whole path at a line end does not swallow the next line's first word, and that word is no link.
  {
    const auto link = find({U"open src/main.cpp", U"now"}, 0, 6);
    CHECK(link && link->uri == mainUri && link->spans == (Spans{{0, 5, 17}}));
    CHECK(!find({U"open src/main.cpp", U"now"}, 1, 0).has_value());
  }
  // A word that does not reach its line end is not joined.
  CHECK(!find({U"src/ma x", U"in.cpp"}, 0, 1).has_value());
  CHECK(!find({U"src/ma", U"x in.cpp"}, 0, 1).has_value());
  // A line that stops well short of its end was not broken by a program: a directory there stays itself.
  {
    const std::vector<std::u32string> text{U"Wrote results to build/                 ", U"output.log was skipped"};
    const auto link = find(text, 0, 18);
    CHECK(link && link->uri == "file://" + cwd + "/build/" && link->spans == (Spans{{0, 17, 23}}));
    CHECK(!find(text, 1, 2).has_value());
  }
  // Single words on the lines after a broken path leave room for the pieces before the hovered one.
  {
    const auto link = find({U"  " + wide(cwd) + U"/sr", U"  c/main.cpp", U"  a", U"  b", U"  c"}, 1, 4);
    CHECK(link && link->uri == mainUri);
  }
  // A URL the terminal wrapped is one link, and so is a URL a program broke at full lines, from any of its pieces.
  {
    const auto link = find({U"go https://exa", U"mple.org/x"}, 1, 2, {0});
    CHECK(link && link->uri == "https://example.org/x" && link->spans == (Spans{{0, 3, 14}, {1, 0, 10}}));
    for (const auto& [row, col] : {std::pair{0, 5}, std::pair{1, 4}, std::pair{2, 3}}) {
      const auto broken = find({U"  go https://exa", U"  mple.org/a/b", U"  /c?d=1. Then"}, row, col);
      CHECK(broken && broken->uri == "https://example.org/a/b/c?d=1"
            && broken->spans == (Spans{{0, 5, 16}, {1, 2, 14}, {2, 2, 8}}));
    }
    CHECK(!find({U"  go https://exa", U"  mple.org/a/b", U"  /c?d=1. Then"}, 2, 11).has_value());
    const auto cut = find({U"go https://exa.org          ", U"then"}, 0, 5);
    CHECK(cut && cut->uri == "https://exa.org" && cut->spans == (Spans{{0, 3, 18}}));
    CHECK(!find({U"go https://exa.org          ", U"then"}, 1, 1).has_value());
  }

  // Every link of a screen, in text order: broken and wrapped ones once, bare names and missing files not at all.
  {
    const auto all = [&](const std::vector<std::u32string>& text, const std::vector<std::size_t>& wraps = {}) {
      std::vector<term::LinkRow> rows;
      for (std::size_t i = 0; i < text.size(); ++i) {
        rows.push_back({.cells = text[i], .wraps = std::ranges::contains(wraps, i)});
      }
      return term::findLinks(rows, cwd);
    };
    std::ofstream(dir / "notes.txt") << "x";
    const auto links = all({U"Preview https://a.example/1, then (http://b.example)", U"notes.txt  src  build", U"  at src/main.cpp:12:8",
                            U"  at notes.txt:3", U"see ./ and / or src/missing.cpp:9", U"url=https://c.example/x"});
    CHECK(links.size() == 5);
    if (links.size() == 5) {
      CHECK(links[0].uri == "https://a.example/1" && links[0].spans == (Spans{{0, 8, 27}}));
      CHECK(links[1].uri == "http://b.example");
      CHECK(links[2].uri == mainUri && links[2].spans == (Spans{{2, 5, 22}}));
      CHECK(links[3].uri == "file://" + cwd + "/notes.txt");
      CHECK(links[4].uri == "https://c.example/x" && links[4].spans == (Spans{{5, 4, 23}}));
    }
    const auto wrapped = all({U"go https://exa", U"mple.org/x and", U"http://d.example"}, {0});
    CHECK(wrapped.size() == 2 && wrapped[0].uri == "https://example.org/x" && wrapped[1].uri == "http://d.example");
    CHECK(all({U"", U"   ", U"$ ls"}).empty());
    const std::u32string prompt = wide(cwd); // the folder a prompt prints is no link, one inside it is
    const auto prompts = all({prompt + U" $ ls", prompt + U"/ $ ls", prompt + U"/src $ ls"});
    CHECK(prompts.size() == 1 && prompts[0].uri == "file://" + cwd + "/src");

    const std::vector<std::u32string> screen(60, std::u32string(U"word and more words https://a.example/1 with src/main.cpp:12 on every single line of a big screen, "
                                                                U"and again a few more words to fill it up to the end"));
    const auto start = std::chrono::steady_clock::now();
    CHECK(all(screen).size() == 120);
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    std::fprintf(stderr, "a full screen took %d ms\n", static_cast<int>(took.count()));
  }
  // One line of 12000 cells that the terminal wrapped: words, a file on every row, and addresses with something before them.
  {
    std::vector<std::u32string> texts;
    std::vector<term::LinkRow> rows;
    for (int i = 0; i < 60; ++i) {
      std::u32string text = U"src/main.cpp:12 --url=https://a.example/1 ";
      while (text.size() < 200) {
        text += U"a b=1 ";
      }
      texts.push_back(text.substr(0, 200));
    }
    for (const std::u32string& text : texts) {
      rows.push_back({.cells = text, .wraps = true});
    }
    const auto start = std::chrono::steady_clock::now();
    const auto links = term::findLinks(rows, cwd);
    const auto took = std::chrono::steady_clock::now() - start;
    CHECK(links.size() == 120);
    CHECK(links.size() == 120 && links[119].uri == "https://a.example/1" && links[119].spans == (Spans{{59, 22, 41}}));
    std::fprintf(stderr, "one long line took %lld ms\n",
                 static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(took).count()));
    CHECK(took < std::chrono::milliseconds(150)); // some ms; half a second when each word read the whole line
  }

  // A marked link says where it leads when its text does not.
  CHECK(term::linkHint("https://a.example/x", "", U"https://a.example/x").empty());
  CHECK(term::linkHint("https://a.example/x", "", U" A.example ").empty());
  CHECK(term::linkHint("https://Other.example/x", "", U"https://bank.example/login") == "other.example");
  CHECK(term::linkHint("https://bank.example@other.example/", "", U"bank.example") == "other.example");
  CHECK(term::linkHint("https://other.example/bank.example", "", U"bank.example") == "other.example");
  CHECK(term::linkHint("https://bank.example.other.example", "", U"bank.example") == "bank.example.other.example");
  CHECK(term::linkHint("https://a.example/issues/12", "", U"#12") == "a.example");
  CHECK(term::linkHint("mailto:me@a.example?subject=x", "", U"write to me") == "me@a.example");
  CHECK(term::linkHint("mailto:me@a.example", "", U"you@a.example") == "me@a.example");
  CHECK(term::linkHint("file:///home/u/My%20notes.txt", "/home/u/My notes.txt", U"'My notes.txt'").empty());
  CHECK(term::linkHint("file:///home/u/src/", "/home/u/src/", U"src").empty());
  CHECK(term::linkHint("file:///home/u/run.sh", "/home/u/run.sh", U"notes.txt") == "run.sh");
  {
    const auto few = term::linkLetters(3);
    CHECK(few == (std::vector<std::string>{"A", "S", "D"}));
    auto many = term::linkLetters(100);
    CHECK(many.size() == 100 && std::ranges::all_of(many, [](const std::string& name) { return name.size() == 2; }));
    std::ranges::sort(many);
    CHECK(std::ranges::adjacent_find(many) == many.end());
    CHECK(term::linkLetters(5000).size() == 26 * 26);
  }

  std::error_code ec;
  fs::remove_all(dir, ec);
  return failures == 0 ? 0 : 1;
}
