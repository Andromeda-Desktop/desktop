#include "i18n/i18n_service.h"
#include "shell/desktop/cards/notes_card_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <atomic>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {

  namespace fs = std::filesystem;
  using namespace std::chrono;
  using desk::notes::LineKind;
  using desktop_cards::notesCard;
  using desktop_cards::NotesCardData;
  using desktop_cards::NotesFacts;
  using desktop_cards::NotesFound;
  using desktop_cards::NotesInput;
  using desktop_cards::notesNextChange;
  using desktop_cards::NotesSettings;
  using desktop_cards::notesSettingsFrom;
  using desktop_cards::NotesShow;
  using desktop_widgets::WidgetSize;

  system_clock::time_point at(int day, int hour, int minute = 0) {
    std::tm tm{};
    tm.tm_year = 2026 - 1900;
    tm.tm_mon = 11;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = minute;
    tm.tm_isdst = -1;
    return system_clock::from_time_t(std::mktime(&tm));
  }

  // A Notes folder read once, as the worker holds it.
  class Folder {
  public:
    Folder()
        : m_root(fs::temp_directory_path() / ("notes-card-" + std::to_string(getpid()))),
          m_index(m_root, {}, desk::notes::Index::Holds::Marks),
          m_store(m_root, [](const fs::path&, std::string_view) { return false; }) {
      fs::remove_all(m_root);
      fs::create_directories(m_root);
    }
    ~Folder() { fs::remove_all(m_root); }

    // `age` hours old.
    void write(const fs::path& note, std::string_view text, int age) {
      fs::create_directories((m_root / note).parent_path());
      std::ofstream(m_root / note, std::ios::binary | std::ios::trunc) << text;
      fs::last_write_time(m_root / note, fs::file_time_type::clock::now() - hours(age));
      const std::atomic<bool> cancel{false};
      (void)m_index.refresh(cancel);
    }

    [[nodiscard]] NotesFacts read(const NotesSettings& settings, std::size_t rows = 10) const {
      return desktop_cards::readNotes(m_index, m_store, settings, rows);
    }
    [[nodiscard]] desk::notes::Store& store() { return m_store; }

  private:
    fs::path m_root;
    desk::notes::Index m_index;
    desk::notes::Store m_store;
  };

  NotesCardData card(NotesFacts facts, NotesSettings settings = {}) {
    return notesCard({.facts = std::move(facts), .settings = std::move(settings), .hour24 = true, .now = at(28, 10, 9)}
    );
  }

  void settingsNameANoteInTheFolder() {
    const fs::path folder = "/home/asha/Documents/Notes";
    TEST_CHECK(notesSettingsFrom({}, folder) == NotesSettings{});
    TEST_CHECK(notesSettingsFrom({{"show", std::string("points")}}, folder).show == NotesShow::Points);
    TEST_CHECK(notesSettingsFrom({{"show", std::string("nonsense")}}, folder).show == NotesShow::Latest);

    const auto one = [&folder](const char* path) {
      return notesSettingsFrom({{"show", std::string("one")}, {"path", std::string(path)}}, folder).note;
    };
    TEST_CHECK(one("/home/asha/Documents/Notes/Work/Launch.md") == "Work/Launch.md");
    TEST_CHECK(one("Work/Launch.md") == "Work/Launch.md");
    // Nothing outside the folder is read, whatever the file says.
    for (const char* outside :
         {"/etc/passwd", "/home/asha/Documents/Other.md", "../Other.md", "", "/home/asha/Documents/Notes/",
          ".deleted/Old.md"}) {
      TEST_CHECK(one(outside).empty());
    }
    // A path left from another choice says nothing.
    TEST_CHECK(notesSettingsFrom({{"path", std::string("Work/Launch.md")}}, folder).note.empty());
  }

  void aNoteShowsItsFirstLines() {
    Folder folder;
    TEST_CHECK(folder.read({}).found == NotesFound::NoNotes);
    TEST_CHECK(folder.read({.show = NotesShow::Points}).found == NotesFound::NoNotes);
    TEST_CHECK(folder.read({.show = NotesShow::One}).found == NotesFound::NotChosen);
    TEST_CHECK(folder.read({.show = NotesShow::One, .note = "Gone.md"}).found == NotesFound::Gone);

    folder.write("Old.md", "Old words\n", 5);
    folder.write(
        "Work/Trip.md", "---\nid: x\n---\n# Trip\n\n- [x] Book the train\n- [ ] Pack @2026-12-28 16:00\nTrip\n", 1
    );
    const NotesFacts latest = folder.read({});
    TEST_CHECK(latest.found == NotesFound::Read && latest.note == "Work/Trip.md" && latest.title == "Trip");
    // The title is said once; a later line with the same words stays.
    TEST_CHECK(latest.lines.size() == 3);
    TEST_CHECK(latest.lines[0].words == "Book the train" && latest.lines[0].done);
    TEST_CHECK(latest.lines[1].words == "Pack" && latest.lines[1].kind == LineKind::Check);
    TEST_CHECK(latest.lines[2].words == "Trip" && latest.lines[2].kind == LineKind::Text);
    TEST_CHECK(folder.read({}, 1).lines.size() == 1);

    const NotesFacts old = folder.read({.show = NotesShow::One, .note = "Old.md"});
    TEST_CHECK(old.title == "Old words" && old.lines.empty());

    // The line a card shows is the one its check ticks.
    const auto& pack = latest.lines[1];
    TEST_CHECK(folder.store()
                   .edit(
                       pack.note,
                       desk::notes::CheckLine{.line = {.content = pack.content, .index = pack.index}, .done = true}
                   )
                   .has_value());
    TEST_CHECK(folder.read({}).lines[1].done);
  }

  void aLongLineIsCut() {
    Folder folder;
    std::string text = "Title\n";
    for (int i = 0; i < 1000; ++i) {
      text += "é";
    }
    folder.write("Long.md", text, 0);
    const std::string words = folder.read({}).lines.at(0).words;
    TEST_CHECK(words.size() <= 400 && words.size() > 390 && words.size() % 2 == 0);
  }

  void pointsComeFromEveryNote() {
    Folder folder;
    folder.write("New.md", "- [ ] First #key\n- [x] Done #key\n- Second #key\n- plain\n", 1);
    folder.write("Mid.md", "nothing marked\n", 2);
    folder.write("Old.md", "- [ ] Third #key\n- [ ] Fourth #key\n", 3);
    folder.write("Older.md", "- [ ] Fifth #key\n- [x] Over #key\n", 4);
    const NotesSettings points{.show = NotesShow::Points};
    const NotesFacts all = folder.read(points);
    TEST_CHECK(all.lines.size() == 5 && all.more == 0);
    TEST_CHECK(all.lines[0].words == "First" && all.lines[0].note == "New.md");
    TEST_CHECK(all.lines[1].words == "Second" && all.lines[1].kind == LineKind::Text);
    TEST_CHECK(all.lines[4].words == "Fifth");
    const NotesFacts some = folder.read(points, 3);
    TEST_CHECK(some.lines.size() == 3 && some.more == 2);
    TEST_CHECK(card(some, points).title == "Key points" && card(some, points).more == "2 more");
  }

  void aCardWithoutLinesSaysWhy() {
    // Nothing flashes before the notes are read.
    TEST_CHECK(!card({}).ready && card({}).notice.title.empty());
    TEST_CHECK(card({.found = NotesFound::NoNotes}).notice.title == "No notes yet");
    TEST_CHECK(card({.found = NotesFound::NoNotes}).notice.button == "Open Notes");
    TEST_CHECK(card({.found = NotesFound::NotChosen}).notice.title == "Choose a note");
    TEST_CHECK(card({.found = NotesFound::Gone}).notice.title == "This note is gone");
    TEST_CHECK(card({.found = NotesFound::Read}, {.show = NotesShow::Points}).notice.title == "No open key points");
    // A note with a title alone is still that note.
    TEST_CHECK(card({.found = NotesFound::Read, .title = "Trip"}).ready);
  }

  void timesReadFromToday() {
    const auto line = [](int day, std::optional<minutes> time, bool done = false) {
      return desktop_cards::NotesFactLine{
          .words = "Call",
          .kind = LineKind::Check,
          .done = done,
          .when =
              desk::notes::When{.date = 2026y / December / std::chrono::day{static_cast<unsigned>(day)}, .time = time},
      };
    };
    const auto shown = [&](const desktop_cards::NotesFactLine& one) {
      return card({.found = NotesFound::Read, .lines = {one}}).lines.at(0);
    };
    TEST_CHECK(shown(line(28, hours(16))).when == "16:00" && !shown(line(28, hours(16))).due);
    TEST_CHECK(shown(line(28, hours(9))).when == "09:00" && shown(line(28, hours(9))).due);
    TEST_CHECK(shown(line(28, {})).when == "Today" && shown(line(28, {})).due);
    TEST_CHECK(shown(line(29, hours(9))).when == "Tomorrow" && !shown(line(29, hours(9))).due);
    TEST_CHECK(shown(line(20, {})).when == "Dec 20" && shown(line(20, {})).due);
    TEST_CHECK(shown(line(20, {}, true)).when.empty() && !shown(line(20, {}, true)).due);
    TEST_CHECK(shown(line(28, {})).checkName == "Tick Call" && shown(line(28, {}, true)).checkName == "Untick Call");

    const auto wait = [&](std::vector<desktop_cards::NotesFactLine> lines) {
      return notesNextChange({.facts = {.found = NotesFound::Read, .lines = std::move(lines)}, .now = at(28, 10, 9)});
    };
    TEST_CHECK(!wait({}).has_value());
    TEST_CHECK(!wait({line(28, hours(16), true)}).has_value());
    TEST_CHECK(wait({line(28, hours(16))}) == at(28, 16) - at(28, 10, 9) + milliseconds(1));
    TEST_CHECK(wait({line(28, hours(9))}) == at(29, 0) - at(28, 10, 9) + milliseconds(1));
  }

} // namespace

TEST_MAIN(notes_card_model) {
  setenv("TZ", "Asia/Kathmandu", 1);
  tzset();
  i18n::Service::instance().init("en");
  settingsNameANoteInTheFolder();
  aNoteShowsItsFirstLines();
  aLongLineIsCut();
  pointsComeFromEveryNote();
  aCardWithoutLinesSaysWhy();
  timesReadFromToday();
  std::println("notes_card_model_test: ok");
  return 0;
}
