#include "shell/desktop/cards/notes_card_model.h"

#include "i18n/i18n.h"
#include "time/time_format.h"
#include "util/string_utils.h"

#include <algorithm>
#include <expected>
#include <ctime>
#include <string_view>
#include <utility>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;
    using TimePoint = std::chrono::system_clock::time_point;

    // More than the largest card shows of one line.
    constexpr std::size_t kLineBytes = 400;

    // The start of `when`, or of the day after it, in the user's time; the calendar normalizes the day.
    TimePoint localTime(const desk::notes::When& when, bool nextDay = false) {
      std::tm tm{};
      tm.tm_year = static_cast<int>(when.date.year()) - 1900;
      tm.tm_mon = static_cast<int>(static_cast<unsigned>(when.date.month())) - 1;
      tm.tm_mday = static_cast<int>(static_cast<unsigned>(when.date.day())) + (nextDay ? 1 : 0);
      tm.tm_min = nextDay ? 0 : static_cast<int>(when.time.value_or(std::chrono::minutes{0}).count());
      tm.tm_isdst = -1;
      return std::chrono::system_clock::from_time_t(std::mktime(&tm));
    }

    std::tm localTm(TimePoint time) {
      const std::time_t raw = std::chrono::system_clock::to_time_t(time);
      std::tm tm{};
      localtime_r(&raw, &tm);
      return tm;
    }

    std::chrono::sys_days localDay(TimePoint time) {
      const std::tm tm = localTm(time);
      return std::chrono::sys_days{
          std::chrono::year{tm.tm_year + 1900} / std::chrono::month{static_cast<unsigned>(tm.tm_mon + 1)}
          / std::chrono::day{static_cast<unsigned>(tm.tm_mday)}
      };
    }

    // A ticked line's time is over with.
    bool showsWhen(const NotesFactLine& line) { return !line.done && line.when && line.when->date.ok(); }

    std::string whenText(const desk::notes::When& when, const NotesInput& input) {
      const auto days = (std::chrono::sys_days{when.date} - localDay(input.now)).count();
      if (days == 0 && when.time) {
        return formatStrftime(input.hour24 ? "%H:%M" : "%-I:%M %p", localTm(localTime(when)));
      }
      if (days == 0) {
        return i18n::tr("desktop-widgets.cards.day.today");
      }
      if (days == 1) {
        return i18n::tr("desktop-widgets.cards.day.tomorrow");
      }
      return formatStrftime("%b %-d", localTm(localTime(when)));
    }

    NotesFactLine factLine(
        const std::filesystem::path& note, std::size_t index, std::string content, std::string words,
        desk::notes::LineKind kind, bool done, const std::optional<desk::notes::When>& when
    ) {
      return {
          .note = note,
          .index = index,
          .content = std::move(content),
          .words = words.size() > kLineBytes ? StringUtils::truncateUtf8(words, kLineBytes) : std::move(words),
          .kind = kind,
          .done = done,
          .when = when,
      };
    }

    // The oldest name wins where two notes are called alike, so the card stays with one.
    std::filesystem::path listNote(const desk::notes::Index& index, const std::string& list) {
      std::filesystem::path found;
      for (const desk::notes::Row& row : index.rows()) {
        if (row.title == list && (found.empty() || row.path < found)) {
          found = row.path;
        }
      }
      return found;
    }

    // Open tasks first, the latest on top, then the ticked ones.
    NotesFacts readTasks(
        const desk::notes::Index& index, const desk::notes::Store& store, const std::string& list, std::size_t rows
    ) {
      NotesFacts facts{.found = NotesFound::Read, .note = listNote(index, list), .title = list};
      if (facts.note.empty()) {
        return facts;
      }
      const auto document = store.load(facts.note);
      if (!document) {
        facts.note.clear();
        return facts;
      }
      const desk::notes::Note note = desk::notes::Note::parse(document->text);
      std::vector<NotesFactLine> ticked;
      for (std::size_t i = note.lines().size(); i-- > 0;) {
        const desk::notes::Line& line = note.lines()[i];
        std::string words = line.kind == desk::notes::LineKind::Check && !line.code ? desk::notes::wordsOf(line)
                                                                                    : std::string();
        if (words.empty()) {
          continue;
        }
        if (line.done) {
          ++facts.ticked;
        }
        std::vector<NotesFactLine>& to = line.done ? ticked : facts.lines;
        if (to.size() >= rows) {
          facts.more += line.done ? 0 : 1;
          continue;
        }
        to.push_back(factLine(facts.note, i, line.content, std::move(words), line.kind, line.done, line.when));
      }
      for (NotesFactLine& line : ticked) {
        if (facts.lines.size() >= rows) {
          break;
        }
        facts.lines.push_back(std::move(line));
      }
      return facts;
    }

    NotesFacts readPoints(const desk::notes::Index& index, const std::vector<desk::notes::Row>& all, std::size_t rows) {
      NotesFacts facts{.found = NotesFound::Read};
      for (const desk::notes::Row& row : all) {
        if (row.keyPoints <= row.keyPointsDone) {
          continue;
        }
        if (facts.lines.size() >= rows) {
          facts.more += row.keyPoints - row.keyPointsDone;
          continue;
        }
        for (desk::notes::ListedLine& line : index.keyPoints(row.path)) {
          if (line.done) {
            continue;
          }
          if (facts.lines.size() >= rows) {
            ++facts.more;
            continue;
          }
          facts.lines.push_back(factLine(
              row.path, line.index, std::move(line.content), std::move(line.text),
              line.check ? desk::notes::LineKind::Check : desk::notes::LineKind::Text, false, line.when
          ));
        }
      }
      return facts;
    }

  } // namespace

  NotesSettings notesSettingsFrom(
      const std::unordered_map<std::string, WidgetSettingValue>& settings, const std::filesystem::path& folder
  ) {
    const auto text = [&settings](const char* key) -> std::string {
      const auto it = settings.find(key);
      const auto* value = it != settings.end() ? std::get_if<std::string>(&it->second) : nullptr;
      return value != nullptr ? *value : std::string();
    };
    NotesSettings out;
    const std::string show = text("show");
    out.show = show == "points" ? NotesShow::Points : (show == "one" ? NotesShow::One : NotesShow::Latest);
    if (out.show == NotesShow::One) {
      std::filesystem::path note = text("path");
      if (note.is_absolute()) {
        note = note.lexically_normal().lexically_relative(folder.lexically_normal());
      }
      if (desk::notes::isNotePath(note)) {
        out.note = std::move(note);
      }
    }
    return out;
  }

  NotesSettings taskSettingsFrom(const std::unordered_map<std::string, WidgetSettingValue>& settings) {
    NotesSettings out{.show = NotesShow::Tasks, .note = {}, .list = i18n::tr("desktop-widgets.gallery.names.todo")};
    if (const auto it = settings.find("list"); it != settings.end()) {
      if (const auto* name = std::get_if<std::string>(&it->second); name != nullptr) {
        // As a note's title reads: one line, no space around it.
        std::string title = StringUtils::trim(*name);
        std::ranges::replace(title, '\n', ' ');
        if (!title.empty()) {
          out.list = std::move(title);
        }
      }
    }
    return out;
  }

  std::size_t notesRows(WidgetSize size, NotesShow show) {
    if (show == NotesShow::Tasks) {
      // The field for a new one takes the foot of the card.
      return size == WidgetSize::Large ? 9 : 3;
    }
    switch (size) {
    case WidgetSize::Large:
      return 10;
    case WidgetSize::Medium:
      return 4;
    case WidgetSize::Small:
    case WidgetSize::Mini:
      break;
    }
    return 5;
  }

  NotesFacts readNotes(
      const desk::notes::Index& index, const desk::notes::Store& store, const NotesSettings& settings, std::size_t rows
  ) {
    if (settings.show == NotesShow::Tasks) {
      return readTasks(index, store, settings.list, rows);
    }
    if (settings.show == NotesShow::One && settings.note.empty()) {
      return {.found = NotesFound::NotChosen};
    }
    std::filesystem::path path = settings.note;
    if (settings.show != NotesShow::One) {
      const std::vector<desk::notes::Row> all = index.rows();
      if (all.empty()) {
        return {.found = NotesFound::NoNotes};
      }
      if (settings.show == NotesShow::Points) {
        return readPoints(index, all, rows);
      }
      path = all.front().path;
    }
    const auto document = store.load(path);
    if (!document) {
      return {.found = NotesFound::Gone};
    }
    const desk::notes::Note note = desk::notes::Note::parse(document->text);
    NotesFacts facts{.found = NotesFound::Read, .note = path, .title = note.title(path.stem().string())};
    bool titleSeen = false;
    for (std::size_t i = 0; i < note.lines().size() && facts.lines.size() < rows; ++i) {
      const desk::notes::Line& line = note.lines()[i];
      std::string words = desk::notes::wordsOf(line);
      if (words.empty() || (line.code && (words.starts_with("```") || words.starts_with("~~~")))) {
        continue;
      }
      if (!titleSeen && words == facts.title) {
        titleSeen = true;
        continue;
      }
      facts.lines.push_back(factLine(
          path, i, line.content, std::move(words), line.code ? desk::notes::LineKind::Text : line.kind, line.done,
          line.when
      ));
    }
    return facts;
  }

  bool addTasks(
      desk::notes::Index& index, desk::notes::Store& store, const std::string& list,
      std::vector<desk::notes::CaptureLine> tasks
  ) {
    for (desk::notes::CaptureLine& task : tasks) {
      task.words = desk::notes::checkLine(task.words);
    }
    std::erase_if(tasks, [](const desk::notes::CaptureLine& task) { return task.words.empty(); });
    if (tasks.empty()) {
      return false;
    }
    desk::notes::Capture what{.target = desk::notes::NewNote{}, .lines = tasks, .keyPoint = false};
    std::expected<std::filesystem::path, desk::notes::Failure> written = std::unexpected(desk::notes::Failure::Missing);
    if (std::filesystem::path note = listNote(index, list); !note.empty()) {
      what.target = std::move(note);
      written = desk::notes::capture(index, store, what);
    }
    if (!written && written.error() == desk::notes::Failure::Missing) {
      what.target = desk::notes::NewNote{};
      what.lines.insert(what.lines.begin(), {.words = list, .when = std::nullopt});
      written = desk::notes::capture(index, store, what);
    }
    if (written) {
      (void)index.update(*written);
    }
    return written.has_value();
  }

  bool clearTicked(desk::notes::Index& index, desk::notes::Store& store, const std::string& list) {
    const std::filesystem::path path = listNote(index, list);
    if (path.empty()) {
      return false;
    }
    const auto document = store.load(path);
    if (!document) {
      return false;
    }
    const desk::notes::Note note = desk::notes::Note::parse(document->text);
    std::string next(note.frontMatter());
    for (const desk::notes::Line& line : note.lines()) {
      if (line.kind != desk::notes::LineKind::Check || line.code || !line.done) {
        next += line.content + line.ending;
      }
    }
    if (!note.editable() || !store.save(path, document->text, next)) {
      return false;
    }
    (void)index.update(path);
    return true;
  }

  NotesCardData notesCard(const NotesInput& input) {
    const auto notice = [](const char* title, const char* line, bool button) {
      return NotesCardData{
          .notice =
              {
                  .symbol = "notes",
                  .title = i18n::tr(title),
                  .line = i18n::tr(line),
                  .button = button ? i18n::tr("desktop-widgets.cards.notes.open") : std::string(),
              }
      };
    };
    const NotesFacts& facts = input.facts;
    switch (facts.found) {
    case NotesFound::Unread:
      return {};
    case NotesFound::NoNotes:
      return notice("desktop-widgets.cards.notes.none-title", "desktop-widgets.cards.notes.none-line", true);
    case NotesFound::NotChosen:
      return notice("desktop-widgets.cards.notes.choose-title", "desktop-widgets.cards.notes.choose-line", false);
    case NotesFound::Gone:
      return notice("desktop-widgets.cards.notes.gone-title", "desktop-widgets.cards.notes.choose-line", false);
    case NotesFound::Read:
      break;
    }
    const bool points = input.settings.show == NotesShow::Points;
    if (points && facts.lines.empty()) {
      return notice("desktop-widgets.cards.notes.no-points-title", "desktop-widgets.cards.notes.no-points-line", true);
    }

    NotesCardData card;
    card.ready = true;
    card.title = points ? i18n::tr("desktop-widgets.cards.notes.points") : facts.title;
    if (input.settings.show == NotesShow::Tasks && facts.lines.empty()) {
      card.empty = i18n::tr("desktop-widgets.cards.todo.empty");
    }
    if (facts.more > 0) {
      card.more = i18n::tr("desktop-widgets.cards.notes.more", "count", std::to_string(facts.more));
    }
    for (const NotesFactLine& line : facts.lines) {
      NotesLine shown{
          .words = line.words,
          .heading = line.kind == desk::notes::LineKind::Heading,
          .check = line.kind == desk::notes::LineKind::Check,
          .done = line.done,
      };
      if (shown.check) {
        shown.checkName = i18n::tr(
            line.done ? "desktop-widgets.cards.notes.untick" : "desktop-widgets.cards.notes.tick", "line", line.words
        );
      }
      if (showsWhen(line)) {
        shown.when = whenText(*line.when, input);
        // A day without a time needs the user from its start.
        shown.due = localTime(*line.when) <= input.now;
      }
      card.lines.push_back(std::move(shown));
    }
    return card;
  }

  std::optional<std::chrono::milliseconds> notesNextChange(const NotesInput& input) {
    std::optional<TimePoint> next;
    for (const NotesFactLine& line : input.facts.lines) {
      if (!showsWhen(line)) {
        continue;
      }
      // Each midnight moves "Tomorrow" on; its time makes a line due.
      const std::chrono::year_month_day today{localDay(input.now)};
      for (const TimePoint at : {localTime({.date = today}, true), localTime(*line.when)}) {
        if (at > input.now && (!next || at < *next)) {
          next = at;
        }
      }
    }
    if (!next) {
      return std::nullopt;
    }
    return std::chrono::ceil<std::chrono::milliseconds>(*next - input.now) + std::chrono::milliseconds{1};
  }

} // namespace desktop_cards
