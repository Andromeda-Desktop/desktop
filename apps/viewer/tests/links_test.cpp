#include "links.h"

#include <cstdio>

using namespace viewer;

namespace {
  int failures = 0;
  void check(const char* what, bool ok) {
    if (!ok) {
      std::fprintf(stderr, "FAIL %s\n", what);
      ++failures;
    }
  }
  void reads(std::string_view text, std::string_view as) {
    const std::string got = links::address(text).value_or("");
    if (got != as) {
      std::fprintf(stderr, "FAIL %.*s is \"%s\"\n", static_cast<int>(text.size()), text.data(), got.c_str());
      ++failures;
    }
  }
  // "p2", "example.org" or the name of a chapter.
  std::string say(const std::vector<links::Offer>& all) {
    std::string out;
    for (const links::Offer& o : all) {
      const auto* place = std::get_if<LinkGoal::Place>(&o.goal.to);
      out += (out.empty() ? "" : "|") + (!o.chapter.empty() ? o.chapter : place != nullptr ? "p" + std::to_string(place->page + 1) : std::get<std::string>(o.goal.to));
    }
    return out;
  }
  void offers(std::string_view typed, std::string_view on, std::string_view to) {
    const Chapters chapters{{.id = 1, .page = 0, .title = "Before you go"}, {.id = 2, .page = 4, .down = 90.0F, .title = "2. The river walk"},
                            {.id = 3, .page = 9, .title = "The hill walk"}, {.id = 4, .title = "Nowhere"}, {.id = 5, .page = 11, .title = "नदी किनार"}};
    const std::string got = say(links::offers(typed, on, 12, chapters, 3));
    if (got != to) {
      std::fprintf(stderr, "FAIL \"%.*s\" offers %s\n", static_cast<int>(typed.size()), typed.data(), got.c_str());
      ++failures;
    }
  }
} // namespace

int main() {
  reads("example.org", "https://example.org");
  reads("  www.example.org/a?b=c#d ", "https://www.example.org/a?b=c#d");
  reads("http://example.org", "http://example.org");
  reads("localhost.lan:8080/x", "https://localhost.lan:8080/x");
  reads("asha@example.org", "mailto:asha@example.org");
  reads("mailto:asha@example.org", "mailto:asha@example.org");
  reads("https://", "");
  reads("3.14", "");
  reads("The end.", "");
  reads("end.", "");
  reads("@example.org", "");
  reads("file:///etc/passwd", "");
  reads("javascript:alert(1).com", "");
  reads("", "");
  check("only the web and mail open", links::opens("https://a.b") && links::opens("mailto:a@b.c") && !links::opens("file:///a") && !links::opens("javascript:a"));
  check("an e-mail is shown without its scheme", links::shown("mailto:a@b.c") == "a@b.c" && links::shown("https://a.b") == "https://a.b");

  offers("5", "", "p5");
  offers("१२", "", "p12");
  offers("13", "", "");
  offers("example.org", "", "https://example.org");
  offers("WALK", "", "2. The river walk|The hill walk");
  offers("the hill", "", "The hill walk");
  offers("नदी", "", "नदी किनार");
  offers("nowhere", "", ""); // it does not say where it goes
  offers("", "", "Before you go|2. The river walk|The hill walk");
  offers("", "The  hill walk ........ 10", "The hill walk|Before you go|2. The river walk");

  const Chapters one{{.id = 1, .page = 3, .title = "4. Fees"}};
  check("words with the name of a chapter mean it", links::offers("", "Fees ... 9", 12, one, 3).front().meant);
  check("other words only offer it", !links::offers("", "Opening", 12, one, 3).front().meant && !links::offers("", "", 12, one, 3).front().meant);
  check("what is typed is meant", links::offers("fee", "", 12, one, 3).front().meant);

  const std::vector<RectF> areas{{1.0F, 2.0F, 3.0F, 4.0F}};
  const auto body = links::bytes(areas, {std::string("https://a.b")});
  check("a body holds its place, areas and address", body.size() == 4 + 4 + 16 + 11 && body[4] == 1 && std::string(body.end() - 11, body.end()) == "https://a.b");
  check("one that goes to a page has no address", links::bytes({}, {LinkGoal::Place{.page = 2, .down = 5.0F}}).size() == 8);
  check("a reply that is cut off is none", links::read(body, 9).empty());
  return failures == 0 ? 0 : 1;
}
