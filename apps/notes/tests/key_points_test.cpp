// Cards from the index of a real folder.
#include "key_points.h"
#include "notes/index.h"
#include "places.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

  using notes::Card;
  using notes::PointFilter;

  int g_failures = 0;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what.c_str());
      ++g_failures;
    }
  }

  const std::chrono::year_month_day kToday = std::chrono::year(2026) / 12 / 24;

  struct Folder {
    fs::path root;
    desk::notes::Index index;
    std::atomic<bool> keep{false};
    int stamp = 0;

    explicit Folder(const fs::path& at) : root(at / "Notes"), index(root, at / "index") {
      fs::create_directories(root / "Work");
    }

    // Each write is newer than the one before it.
    void put(const std::string& name, const std::string& body) {
      const fs::path file = root / name;
      std::ofstream(file, std::ios::binary) << "---\nid: " << file.stem().string() << "\n---\n" << body;
      fs::last_write_time(file, fs::file_time_type(std::chrono::hours(24 * 365 * 3)) + std::chrono::seconds(++stamp));
    }

    notes::Catalogue catalogue() {
      index.refresh(keep);
      notes::Catalogue out;
      out.rows = index.rows();
      out.lines = index.lines();
      return out;
    }
  };

  // "title: words|words; title: words"
  std::string listed(const std::vector<Card>& cards) {
    std::string out;
    for (const Card& card : cards) {
      out += (out.empty() ? "" : "; ") + card.title + ":";
      for (const desk::notes::ListedLine* point : card.points) {
        out += (point->done ? " +" : " -") + notes::shownLine(*point).text;
      }
    }
    return out;
  }

  void expect(const std::vector<Card>& cards, const std::string& wanted, const std::string& what) {
    check(listed(cards) == wanted, what + "\n  got    " + listed(cards) + "\n  wanted " + wanted);
  }

  void filters(const fs::path& at) {
    Folder folder(at);
    folder.put("Work/Old.md", "# Old\n- [ ] pay rent @2026-12-20 #key\n- [x] sign #key\nplain line\n- [ ] not key\n");
    folder.put("Later.md", "# Later\n- [ ] ship @2026-12-30 #key\n- someday #key\n- [ ] today @2026-12-24 09:00 #key\n");
    folder.put("Timed.md", "# Timed\n- [ ] day only @2026-12-24 #key\n- [ ] early @2026-12-24 08:00 #key\n");
    const notes::Catalogue catalogue = folder.catalogue();

    expect(notes::keyCards(catalogue, PointFilter::Open, kToday),
           "Timed: -day only -early; Later: -ship -someday -today; Old: -pay rent",
           "open: cards by the last change, lines in the note's order");
    expect(notes::keyCards(catalogue, PointFilter::Due, kToday),
           "Old: -pay rent; Timed: -day only -early; Later: -ship -today",
           "due: overdue first, then by the soonest time of each card");
    expect(notes::keyCards(catalogue, PointFilter::Today, kToday),
           "Old: -pay rent; Timed: -day only -early; Later: -today", "today: due today or earlier");
    expect(notes::keyCards(catalogue, PointFilter::Done, kToday), "Old: +sign", "done");

    const std::vector<desk::notes::Row> found{catalogue.rows.back()};
    expect(notes::keyCards(catalogue, PointFilter::Open, kToday, &found), "Old: -pay rent",
           "a search leaves the cards of its notes");
    const std::vector<desk::notes::Row> nothing;
    expect(notes::keyCards(catalogue, PointFilter::Open, kToday, &nothing), "", "a search with no match");

    const auto cards = notes::keyCards(catalogue, PointFilter::Open, kToday);
    check(cards.size() == 3 && cards[2].notebook == "Work" && cards[2].noteId == "Old", "a card names its note");
  }

  void held(const fs::path& at) {
    Folder folder(at);
    folder.put("A.md", "# A\n- [ ] one #key\n- [ ] two #key\n");
    folder.put("B.md", "# B\n- [ ] three #key\n");
    const notes::Catalogue before = folder.catalogue();
    const auto shown = notes::keyCards(before, PointFilter::Open, kToday);
    expect(shown, "B: -three; A: -one -two", "before the check");

    // The check makes A the newest note.
    folder.put("A.md", "# A\n- [x] one #key\n- [ ] two #key\n");
    notes::Catalogue after = folder.catalogue();
    const auto next = notes::keyCards(after, PointFilter::Open, kToday);
    expect(next, "A: -two; B: -three", "with no pointer the cards move");
    expect(notes::keepPlaces(shown, next, after), "B: -three; A: +one -two", "under the pointer nothing moves");

    folder.put("A.md", "# A\n- [ ] new #key\n- [x] one #key\n");
    folder.put("C.md", "# C\n- [ ] four #key\n");
    after = folder.catalogue();
    expect(notes::keepPlaces(shown, notes::keyCards(after, PointFilter::Open, kToday), after),
           "B: -three; A: -new +one; C: -four", "a removed line goes, a new line and note come in");

    fs::remove(folder.root / "B.md");
    after = folder.catalogue();
    expect(notes::keepPlaces(shown, notes::keyCards(after, PointFilter::Open, kToday), after),
           "A: -new +one; C: -four", "a deleted note goes");
  }

  void equalWords(const fs::path& at) {
    Folder folder(at);
    folder.put("A.md", "# A\n- [ ] call #key\n- [ ] call #key\n");
    const notes::Catalogue before = folder.catalogue();
    const auto shown = notes::keyCards(before, PointFilter::Open, kToday);
    folder.put("A.md", "# A\n- [ ] call #key\n- [x] call #key\n");
    const notes::Catalogue after = folder.catalogue();
    expect(notes::keepPlaces(shown, notes::keyCards(after, PointFilter::Open, kToday), after), "A: -call +call",
           "two lines with the same words keep their own checks");
  }

  void shownWords(const fs::path& at) {
    Folder folder(at);
    folder.put("A.md",
               "# A\n- [ ] send ==the final photos== to [Asha](Asha.md) @2026-12-24 #key\n## ==Heading== #key\n");
    const notes::Catalogue catalogue = folder.catalogue();
    check(catalogue.lines.size() == 2, "two points");
    if (catalogue.lines.size() != 2) {
      return;
    }
    const notes::ShownLine line = notes::shownLine(catalogue.lines[0]);
    check(line.text == "send the final photos to Asha", "marks are hidden, got '" + line.text + "'");
    check(line.highlights.size() == 1
              && line.text.substr(line.highlights[0].begin, line.highlights[0].end - line.highlights[0].begin)
                  == "the final photos",
          "the highlight follows the words");
    check(notes::shownLine(catalogue.lines[1]).text == "Heading", "a heading shows its words");
  }

  // Today lists and counts every open line with a day up to today; Key Points only the marked ones.
  void dated(const fs::path& at) {
    Folder folder(at);
    folder.put("A.md",
               "# A\n- [ ] plain @2026-12-24 10:00\ncall Asha @2026-12-23\n- [x] paid @2026-12-24\n"
               "- [ ] later @2026-12-25\n- [ ] undated\n- [ ] marked @2026-12-24 #key\n");
    const notes::Catalogue before = folder.catalogue();
    const auto today = notes::keyCards(before, PointFilter::Today, kToday);
    expect(today, "A: -plain -call Asha -marked", "today: key point or not");
    check(notes::countPlaces(before, kToday).today == 3, "the sidebar counts the lines Today lists");
    check(notes::countPlaces(before, kToday).keyPoints == 1, "Key Points counts the marked lines");
    check(notes::notesIn(before, {.place = notes::Place::Today, .notebook = {}}, kToday).size() == 1,
          "a note with only plain due lines is of Today");
    expect(notes::keyCards(before, PointFilter::Open, kToday), "A: -marked", "key points: open");
    expect(notes::keyCards(before, PointFilter::Due, kToday), "A: -marked", "key points: due");
    expect(notes::keyCards(before, PointFilter::Done, kToday), "", "key points: done");
    const auto key = notes::keyCards(before, PointFilter::Open, kToday);

    folder.put("A.md",
               "# A\n- [x] plain @2026-12-24 10:00\ncall Asha @2026-12-23\n- [x] paid @2026-12-24\n"
               "- [ ] later @2026-12-25\n- [ ] undated\n- [ ] marked @2026-12-24\n");
    const notes::Catalogue after = folder.catalogue();
    expect(notes::keepPlaces(today, notes::keyCards(after, PointFilter::Today, kToday), after),
           "A: +plain -call Asha -marked", "a ticked plain line stays under the pointer");
    expect(notes::keepPlaces(key, notes::keyCards(after, PointFilter::Open, kToday), after), "",
           "a line that lost its mark leaves Key Points");
  }

  void columns() {
    const desk::notes::ListedLine point;
    const auto card = [&](std::size_t lines) {
      Card out;
      out.points.assign(lines, &point);
      return out;
    };
    const std::vector<Card> cards{card(4), card(1), card(1), card(1)};
    const auto two = notes::placeCards(cards, 2, 52.0F, 36.0F, 16.0F, 16.0F);
    check(two.size() == 4 && two[0].column == 0 && two[1].column == 1 && two[2].column == 1 && two[3].column == 0,
          "each card goes to the shorter column");
    check(two[0].height == 212.0F && two[2].y == 120.0F && two[3].y == 228.0F, "cards stack with the gap");
    const auto one = notes::placeCards(cards, 1, 52.0F, 36.0F, 16.0F, 16.0F);
    check(one.size() == 4 && one[3].column == 0 && one[3].y == 228.0F + 120.0F + 120.0F, "one column stacks all");
  }

} // namespace

int main() {
  char pattern[] = "/var/tmp/notes-points-XXXXXX";
  const char* made = mkdtemp(pattern);
  if (made == nullptr) {
    return 1;
  }
  const fs::path base = made;
  int number = 0;
  for (const auto run : {filters, held, equalWords, shownWords, dated}) {
    const fs::path at = base / std::to_string(number++);
    fs::create_directories(at);
    run(at);
  }
  columns();
  std::error_code error;
  fs::remove_all(base, error);
  if (g_failures == 0) {
    std::printf("key_points_test: ok\n");
  }
  return g_failures == 0 ? 0 : 1;
}
