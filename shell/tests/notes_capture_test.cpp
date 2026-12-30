// What quick capture writes: the lines, where they go, and the note of the day.
#include "notes/capture.h"
#include "notes/index.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <atomic>
#include <chrono>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {

  namespace fs = std::filesystem;
  using namespace desk::notes;
  using std::chrono::day;
  using std::chrono::month;
  using std::chrono::minutes;
  using std::chrono::year;
  using Date = std::chrono::year_month_day;

  const std::atomic<bool> kGo = false;

  std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  // The body of a note: the lines under its front matter.
  std::string body(const std::string& text) {
    const Note note = Note::parse(text);
    return text.substr(note.frontMatter().size());
  }

  // One writer: its own index and store over the folder.
  struct Writer {
    Index index;
    Store store;

    explicit Writer(const fs::path& root)
        : index(root, {}, Index::Holds::Marks),
          store(root, [this](const fs::path& note, std::string_view id) { return index.isCopy(note, id); }) {}

    void see() { (void)index.refresh(kGo); }

    std::expected<fs::path, Failure> write(const CaptureTarget& target, std::string_view typed, bool keyPoint = true,
                                           const std::optional<Phrase>& phrase = std::nullopt) {
      return capture(index, store, {.target = target, .lines = captureLines(typed, phrase), .keyPoint = keyPoint});
    }
  };

  struct Folder {
    fs::path base;
    fs::path root;

    explicit Folder(std::string_view name)
        : base(fs::path("/var/tmp/agent/notes-capture-run") / (std::string(name) + "-" + std::to_string(getpid()))),
          root(base / "Notes") {
      fs::remove_all(base);
      fs::create_directories(root);
    }
    ~Folder() { fs::remove_all(base); }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;

    void spit(const fs::path& note, std::string_view text) const {
      fs::create_directories((root / note).parent_path());
      std::ofstream out(root / note, std::ios::binary | std::ios::trunc);
      out << text;
    }
    [[nodiscard]] std::string text(const fs::path& note) const { return slurp(root / note); }
    [[nodiscard]] std::size_t count() const {
      std::size_t found = 0;
      for (auto it = fs::recursive_directory_iterator(root); it != fs::recursive_directory_iterator(); ++it) {
        if (it->path().filename() == ".deleted") {
          it.disable_recursion_pending();
        } else if (it->path().extension() == ".md") {
          ++found;
        }
      }
      return found;
    }
  };

  const Date kDay = year(2026) / month(12) / day(24);
  const Date kNext = year(2026) / month(12) / day(25);
  const When kAt{kNext, minutes(16 * 60)};

  Phrase at(std::string_view text, std::string_view words, const When& when = kAt) {
    const std::size_t begin = text.find(words);
    TEST_CHECK(begin != std::string_view::npos);
    return {{begin, begin + words.size()}, when};
  }

  void takesThePhraseOut() {
    const auto one = [](std::string_view typed, std::string_view said) {
      const auto lines = captureLines(typed, at(typed, said));
      TEST_CHECK(lines.size() == 1 && lines[0].when == kAt);
      return lines[0].words;
    };
    TEST_CHECK(one("Call Asha tomorrow 4 pm", "tomorrow 4 pm") == "Call Asha");
    TEST_CHECK(one("tomorrow 4 pm call Asha", "tomorrow 4 pm") == "call Asha");
    TEST_CHECK(one("tomorrow 4 pm, call Asha", "tomorrow 4 pm") == "call Asha");
    TEST_CHECK(one("Call Asha tomorrow.", "tomorrow") == "Call Asha.");
    TEST_CHECK(one("Call Asha, tomorrow", "tomorrow") == "Call Asha");
    TEST_CHECK(one("Call Asha tomorrow about rent", "tomorrow") == "Call Asha about rent");
    TEST_CHECK(one("Call Asha (friday 9:30) now", "friday 9:30") == "Call Asha now");
    // Nothing else in the line: its words stay, or there would be nothing to remind of.
    TEST_CHECK(one("tomorrow 4 pm", "tomorrow 4 pm") == "tomorrow 4 pm");

    const std::string typed = "\nbuy milk\r\n\ncall at 4 pm\n\n";
    const auto lines = captureLines(typed, at(typed, "at 4 pm"));
    TEST_CHECK(lines.size() == 3 && lines[0].words == "buy milk" && !lines[0].when);
    TEST_CHECK(lines[1].words.empty() && !lines[1].when);
    TEST_CHECK(lines[2].words == "call" && lines[2].when == kAt);
    TEST_CHECK(captureLines("", std::nullopt).empty() && captureLines(" \n ", std::nullopt).empty());
  }

  void writesTheLine() {
    const Folder folder("line");
    Writer writer(folder.root);
    const auto write = [&](std::string_view before, std::string_view typed, bool key,
                           const std::optional<Phrase>& phrase = std::nullopt) {
      folder.spit("n.md", before);
      writer.see();
      TEST_CHECK(writer.write(fs::path("n.md"), typed, key, phrase).has_value());
      return folder.text("n.md");
    };
    TEST_CHECK(write("# N\n", "milk", true) == "# N\n- [ ] milk #key\n");
    TEST_CHECK(write("# N\n", "milk", false) == "# N\nmilk\n");
    TEST_CHECK(write("# N\n", "call tomorrow", false, at("call tomorrow", "tomorrow", {kNext, {}}))
               == "# N\n- [ ] call @2026-12-25\n");
    TEST_CHECK(write("# N\n", "call 16:00", true, at("call 16:00", "16:00")) == "# N\n- [ ] call @2026-12-25 16:00 #key\n");
    // Into the check list the note ends with, before its blank lines.
    TEST_CHECK(write("- [ ] a\n- [x] b\n\n\n", "c", true) == "- [ ] a\n- [x] b\n- [ ] c #key\n\n\n");
    TEST_CHECK(write("- [ ] a\n  more of a\n\n", "c", true) == "- [ ] a\n  more of a\n- [ ] c #key\n\n");
    TEST_CHECK(write("- [ ] a\n\ntext\n\n", "c", true) == "- [ ] a\n\ntext\n\n- [ ] c #key\n");
    TEST_CHECK(write("- [ ] a\n- bullet\n", "c", true) == "- [ ] a\n- bullet\n- [ ] c #key\n");
    TEST_CHECK(write("- [ ] a\n\n", "plain", false) == "- [ ] a\n\nplain\n");
    TEST_CHECK(write("- [ ] a\n\n", "one\ntwo", true) == "- [ ] a\n- [ ] one #key\n- [ ] two #key\n\n");
    TEST_CHECK(write("a", "b", false) == "a\nb");
    TEST_CHECK(write("", "b", true) == "- [ ] b #key\n");

    // A list mark that was typed is not doubled; a ticked line stays ticked.
    for (const auto& [typed, check] : {std::pair{"- buy milk", "- [ ] buy milk"}, {"* buy milk", "- [ ] buy milk"},
                                       {"- [ ] buy milk", "- [ ] buy milk"}, {"- [x] buy milk", "- [x] buy milk"},
                                       {"-5 degrees", "- [ ] -5 degrees"}, {"1. buy milk", "- [ ] 1. buy milk"}}) {
      const std::string words = typed;
      TEST_CHECK(write("", words, true) == std::string(check) + " #key\n");
      TEST_CHECK(write("", words, false) == words + "\n");
    }
    for (const auto& [typed, check] : {std::pair{"- buy milk tomorrow", "- [ ] buy milk"},
                                       {"* buy milk tomorrow", "- [ ] buy milk"},
                                       {"- [ ] buy milk tomorrow", "- [ ] buy milk"},
                                       {"- [x] buy milk tomorrow", "- [x] buy milk"},
                                       {"-5 degrees tomorrow", "- [ ] -5 degrees"},
                                       {"1. buy milk tomorrow", "- [ ] 1. buy milk"}, {"- tomorrow", "- [ ] tomorrow"}}) {
      const Phrase when = at(typed, "tomorrow", {kNext, {}});
      TEST_CHECK(write("", typed, false, when) == std::string(check) + " @2026-12-25\n");
      TEST_CHECK(write("", typed, true, when) == std::string(check) + " @2026-12-25 #key\n");
    }
    // A mark with nothing behind it is an empty line.
    for (const std::string_view mark : {"-", "* ", "- [ ]", "- [x] "}) {
      TEST_CHECK(captureLines(mark, std::nullopt).empty());
    }
    TEST_CHECK(write("", "a\n-\nb", true) == "- [ ] a #key\n- [ ] b #key\n\n");

    // A note that left since the panel opened.
    fs::remove(folder.root / "n.md");
    const auto gone = writer.write(fs::path("n.md"), "late");
    TEST_CHECK(!gone && gone.error() == Failure::Missing && folder.count() == 0);
    TEST_CHECK(!writer.write(NewNote{}, "  ").has_value() && folder.count() == 0);
  }

  void writesANewNote() {
    const Folder folder("new");
    Writer writer(folder.root);
    const auto plain = writer.write(NewNote{}, "Shopping\nmilk\neggs");
    TEST_CHECK(plain && *plain == "Shopping.md");
    TEST_CHECK(body(folder.text(*plain)) == "# Shopping\n- [ ] milk #key\n- [ ] eggs #key\n");
    const std::string typed = "Call Asha tomorrow 4 pm";
    const auto timed = writer.write(NewNote{}, typed, true, at(typed, "tomorrow 4 pm"));
    TEST_CHECK(timed && *timed == "Call Asha.md");
    TEST_CHECK(body(folder.text(*timed)) == "# Call Asha @2026-12-25 16:00\n");
    writer.see();
    const auto rows = writer.index.rows();
    TEST_CHECK(rows.size() == 2);
    const auto marked = writer.write(NewNote{}, "# Plan", false);
    TEST_CHECK(marked && body(folder.text(*marked)) == "# Plan\n");
    for (const std::string_view listed : {"- Trip", "* Trip", "- [ ] Trip", "- [x] Trip"}) {
      const auto trip = writer.write(NewNote{}, std::string(listed), false);
      TEST_CHECK(trip && body(folder.text(*trip)) == "# Trip\n");
    }
  }

  // An open note with words not yet saved keeps both.
  void mergesWithAnOpenNote() {
    const Folder folder("merge");
    Writer writer(folder.root);
    Writer app(folder.root);
    folder.spit("Plan.md", "# Plan\nfirst\n");
    writer.see();
    const auto open = app.store.load("Plan.md");
    TEST_CHECK(open.has_value());
    TEST_CHECK(writer.write(fs::path("Plan.md"), "captured").has_value());
    const auto saved = app.store.save("Plan.md", open->text, "# Plan\nfirst, with more\n");
    TEST_CHECK(saved.has_value());
    TEST_CHECK(saved->text.find("first, with more\n") != std::string::npos);
    TEST_CHECK(saved->text.find("- [ ] captured #key\n") != std::string::npos);
  }

  void findsTheNoteOfTheDay() {
    const Folder folder("day");
    Writer writer(folder.root);
    const DayNote today{kDay, "24 December 2026"};
    const auto made = writer.write(today, "milk");
    TEST_CHECK(made && *made == "24 December 2026.md");
    Note note = Note::parse(folder.text(*made));
    TEST_CHECK(note.field("day") == "2026-12-24" && note.field("id") && note.field("created"));
    TEST_CHECK(body(folder.text(*made)) == "# 24 December 2026\n- [ ] milk #key\n");
    writer.see();
    TEST_CHECK(writer.write(today, "eggs") == *made && folder.count() == 1);

    // Another title, file, folder and language: still the note of that day.
    std::string renamed = folder.text(*made);
    renamed.replace(renamed.find("# 24 December 2026"), 18, "# Christmas Eve");
    folder.spit("Home/Eve.md", renamed);
    fs::remove(folder.root / *made);
    writer.see();
    const auto found = writer.write(DayNote{kDay, "24. Dezember 2026"}, "bread");
    TEST_CHECK(found && *found == "Home/Eve.md" && folder.count() == 1);
    TEST_CHECK(body(folder.text(*found)).ends_with("- [ ] eggs #key\n- [ ] bread #key\n"));
    writer.see();
    TEST_CHECK(writer.index.captureTargets(kDay).today->path == "Home/Eve.md");
    TEST_CHECK(writer.index.captureTargets(kDay).today->title == "Christmas Eve");
    TEST_CHECK(!writer.index.captureTargets(kNext).today);

    // Deleted: it stays deleted and a new one is made.
    const auto deleted = writer.store.remove("Home/Eve.md");
    TEST_CHECK(deleted.has_value());
    const std::string before = folder.text(*deleted);
    writer.see();
    TEST_CHECK(!writer.index.captureTargets(kDay).today);
    const auto again = writer.write(today, "tea");
    TEST_CHECK(again && *again == "24 December 2026.md" && folder.text(*deleted) == before && folder.count() == 1);

    // Deleted before the writer saw it.
    writer.see();
    const auto unseen = writer.store.remove(*again);
    TEST_CHECK(unseen.has_value());
    const auto made2 = writer.write(today, "coffee");
    TEST_CHECK(made2 && body(folder.text(*made2)) == "# 24 December 2026\n- [ ] coffee #key\n");

    // The next day has its own.
    writer.see();
    const auto next = writer.write(DayNote{kNext, "25 December 2026"}, "later");
    TEST_CHECK(next && *next == "25 December 2026.md" && folder.count() == 2);
  }

  void theOlderOfTwoCounts() {
    const Folder folder("two");
    Writer first(folder.root);
    Writer second(folder.root);
    const DayNote today{kDay, "24 December 2026"};
    second.see();
    const auto one = first.write(today, "one");
    // The second writer has not seen the first one's note yet.
    const auto two = second.write(today, "two");
    TEST_CHECK(one && two && *one != *two && folder.count() == 2);
    // Which is older is what their front matter says, whatever their names.
    std::string older = folder.text(*two);
    Note note = Note::parse(older);
    TEST_CHECK(note.setField("created", std::string("2020-01-01T00:00:00Z")));
    folder.spit(*two, note.text());
    first.see();
    second.see();
    TEST_CHECK(first.index.captureTargets(kDay).today->path == *two);
    TEST_CHECK(first.write(today, "three") == *two && second.write(today, "four") == *two);
    TEST_CHECK(body(folder.text(*two)).ends_with("- [ ] two #key\n- [ ] three #key\n- [ ] four #key\n"));
  }

  void theDayIsThatOfEnter() {
    const auto utc = [](int d, int h, int m) {
      std::tm tm{};
      tm.tm_year = 126;
      tm.tm_mon = 11;
      tm.tm_mday = d;
      tm.tm_hour = h;
      tm.tm_min = m;
      return timegm(&tm);
    };
    const DayNote before = dayNoteAt(utc(24, 23, 59), "%-d %B %Y");
    const DayNote after = dayNoteAt(utc(25, 0, 0), "%-d %B %Y");
    TEST_CHECK(before.day == kDay && before.title == "24 December 2026");
    TEST_CHECK(after.day == kNext && after.title == "25 December 2026");
  }

  void namesWhereItCanGo() {
    const Folder folder("targets");
    Writer writer(folder.root);
    TEST_CHECK(!writer.index.captureTargets(kDay).last && !writer.index.captureTargets(kDay).today);
    const auto at = [&](const fs::path& note, int hours) {
      fs::last_write_time(folder.root / note, fs::file_time_type::clock::now() - std::chrono::hours(hours));
    };
    folder.spit("Old.md", "# Old\n");
    at("Old.md", 3);
    folder.spit("Work/Website launch.md", "# Website launch\n");
    at("Work/Website launch.md", 1);
    folder.spit(".deleted/Gone.md", "# Gone\n");
    folder.spit("binary.md", std::string("\xff\xfe\n"));
    writer.see();
    const CaptureTargets targets = writer.index.captureTargets(kDay);
    TEST_CHECK(targets.last && targets.last->path == "Work/Website launch.md" && targets.last->title == "Website launch");
    TEST_CHECK(!targets.today);
    TEST_CHECK(writer.write(fs::path("Old.md"), "x").has_value());
    writer.see();
    TEST_CHECK(writer.index.captureTargets(kDay).last->path == "Old.md");
  }

  // Captures from two writers into the note of the day, with renames and deletes between.
  void model() {
    std::mt19937 random(20261224);
    for (int round = 0; round < 40; ++round) {
      const Folder folder("model" + std::to_string(round));
      Writer writers[] = {Writer(folder.root), Writer(folder.root)};
      std::multiset<std::string> live; // the captured words in notes not deleted
      std::vector<std::string> inDay;  // the words of the day's note
      fs::path day;
      for (int step = 0; step < 30; ++step) {
        Writer& writer = writers[random() % 2];
        writer.see();
        const unsigned what = random() % 10;
        if (what < 7) {
          const std::string word = "w" + std::to_string(round) + "-" + std::to_string(step);
          const auto wrote = writer.write(DayNote{kDay, "24 December 2026"}, word);
          TEST_CHECK(wrote.has_value());
          TEST_CHECK(day.empty() || *wrote == day);
          day = *wrote;
          inDay.push_back(word);
        } else if (what < 9 && !day.empty()) {
          const fs::path moved = fs::path(what == 7 ? "A" : "B") / ("n" + std::to_string(step) + ".md");
          fs::create_directories((folder.root / moved).parent_path());
          fs::rename(folder.root / day, folder.root / moved);
          day = moved;
        } else if (!day.empty()) {
          TEST_CHECK(writer.store.remove(day).has_value());
          day.clear();
          inDay.clear();
        }
        TEST_CHECK(folder.count() == (day.empty() ? 0U : 1U));
        if (!day.empty()) {
          const std::string text = folder.text(day);
          for (const std::string& word : inDay) {
            TEST_CHECK(text.find("- [ ] " + word + " #key\n") != std::string::npos);
          }
        }
      }
    }
  }

} // namespace

TEST_MAIN(notes_capture) {
  std::setlocale(LC_ALL, "C.UTF-8");
  setenv("TZ", "UTC", 1);
  tzset();
  takesThePhraseOut();
  writesTheLine();
  writesANewNote();
  mergesWithAnOpenNote();
  findsTheNoteOfTheDay();
  theOlderOfTwoCounts();
  theDayIsThatOfEnter();
  namesWhereItCanGo();
  model();
  std::puts("notes_capture: ok");
  return 0;
}
