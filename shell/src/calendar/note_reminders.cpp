#include "calendar/note_reminders.h"

#include "calendar/calendar_reminders.h"

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <map>

namespace note_reminders {

  namespace {

    using desk::notes::Index;
    using desk::notes::LocalTime;
    using desk::notes::Store;
    using desk::notes::TimedLine;

    constexpr std::chrono::hours kWrongClock{24};

    Instant instantOf(LocalTime at, const std::chrono::time_zone& zone) { return calendar::localInstant(at, zone); }

    struct Read {
      desk::notes::Note note;
      std::string title;
    };

    // The notes of one pass, each read once.
    class Reader {
    public:
      explicit Reader(const Store& store) : m_store(store) {}

      const std::optional<Read>& at(const std::filesystem::path& path) {
        const auto [known, added] = m_read.try_emplace(path);
        if (added) {
          if (auto document = m_store.load(path)) {
            auto note = desk::notes::Note::parse(std::move(document->text));
            std::string title = note.title(path.stem().string());
            known->second.emplace(std::move(note), std::move(title));
          }
        }
        return known->second;
      }

    private:
      const Store& m_store;
      std::map<std::filesystem::path, std::optional<Read>> m_read;
    };

    Reminder reminderOf(const std::filesystem::path& path, const Read& read, std::size_t index, LocalTime at) {
      const desk::notes::Line& line = read.note.lines()[index];
      return {
          .path = path,
          .line = {line.content, index},
          .words = desk::notes::wordsOf(line),
          .title = read.title,
          .at = at,
          .check = line.kind == desk::notes::LineKind::Check,
          .lines = read.note.lines().size(),
      };
    }

    // The line of `shown` in this note: by its content, the nearest one, at the time it reminded of.
    std::optional<std::size_t> findOpen(const Read& read, const Reminder& shown) {
      const auto& lines = read.note.lines();
      const auto away = [&](std::size_t index) {
        return std::abs(static_cast<std::ptrdiff_t>(index) - static_cast<std::ptrdiff_t>(shown.line.index));
      };
      std::optional<std::size_t> best;
      for (std::size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].content == shown.line.content && desk::notes::openTime(lines[i]) == shown.at
            && (!best || away(i) < away(*best))) {
          best = i;
        }
      }
      return best;
    }

  } // namespace

  Due due(const Index& index, const Store& store, const Query& query) {
    using std::chrono::days;
    using std::chrono::floor;
    using std::chrono::minutes;
    const auto& zone = *query.zone;
    const auto wall = [&](Instant instant) { return floor<minutes>(zone.to_local(instant)); };
    // Two days cover every offset change between a wall time and its instant.
    const LocalTime end = wall(std::max(query.after, query.until)) + days(2);

    Due out;
    Reader reader(store);
    std::optional<TimedLine> read;
    for (const TimedLine& line : index.timed(wall(query.after) - days(2), end)) {
      const Instant instant = instantOf(line.at, zone);
      if (instant > query.until) {
        out.next = instant;
        break;
      }
      if (instant <= query.after || (read && read->path == line.path && read->at == line.at)) {
        continue;
      }
      read = line;
      // The note as it is now: the index may be behind the file.
      if (const auto& found = reader.at(line.path)) {
        for (std::size_t i = 0; i < found->note.lines().size(); ++i) {
          if (desk::notes::openTime(found->note.lines()[i]) == line.at) {
            out.lines.push_back(reminderOf(line.path, *found, i, line.at));
          }
        }
      }
    }
    if (!out.next) {
      if (const auto next = index.nextTimed(end + minutes(1))) {
        out.next = instantOf(*next, zone);
      }
    }
    return out;
  }

  std::vector<std::optional<Reminder>>
  stillOpen(const Index& index, const Store& store, const std::vector<Reminder>& shown) {
    Reader reader(store);
    std::vector<std::optional<Reminder>> out;
    for (const Reminder& one : shown) {
      std::optional<Reminder>& open = out.emplace_back();
      const auto& own = reader.at(one.path);
      if (own && one.path.begin()->string() != desk::notes::kDeletedFolder) {
        if (const auto at = findOpen(*own, one)) {
          open = reminderOf(one.path, *own, *at, one.at);
        } else if (one.line.index < own->note.lines().size() && own->note.lines().size() == one.lines
                   && desk::notes::openTime(own->note.lines()[one.line.index]) == one.at) {
          open = reminderOf(one.path, *own, one.line.index, one.at);
        }
        continue;
      }
      // The note went to another name or notebook.
      for (const TimedLine& line : index.timed(one.at, one.at)) {
        const auto& other = reader.at(line.path);
        if (other) {
          if (const auto at = findOpen(*other, one)) {
            open = reminderOf(line.path, *other, *at, one.at);
            break;
          }
        }
      }
    }
    return out;
  }

  Reminders::Reminders(Hooks hooks, std::optional<Instant> remembered)
      : m_hooks(std::move(hooks)), m_until(remembered), m_remembered(remembered) {}

  void Reminders::evaluate(Instant now, const std::chrono::time_zone& zone) {
    m_now = now;
    m_zone = &zone;
    if (m_asking) {
      m_again = true;
      return;
    }
    if (!m_until || *m_until - now > kWrongClock) {
      m_past.clear();
      m_until = now;
      remember(now);
    }
    m_asking = true;
    m_next.reset();
    const Query query{*m_until, now, &zone};
    m_hooks.due(query, [this, query](Due found) { answer(query, std::move(found)); });
  }

  void Reminders::answer(const Query& query, Due found) {
    m_asking = false;
    const auto passed = [&](const TimedLine& past) { return instantOf(past.at, *query.zone) <= query.until; };
    const bool write = !found.lines.empty() || std::ranges::any_of(m_past, passed);
    std::erase_if(found.lines, [&](const Reminder& line) {
      return std::ranges::any_of(m_past, [&](const TimedLine& past) {
        return past.at == line.at && past.path == line.path;
      });
    });

    const std::size_t few = std::min(found.lines.size(), calendar::kMaxCatchUpNotifications);
    for (std::size_t i = 0; i < few; ++i) {
      if (const std::uint32_t id = m_hooks.notify(found.lines[i]); id != 0) {
        m_shown.emplace_back(id, found.lines[i]);
        if (m_shown.size() > kMaxShown) {
          m_shown.pop_front();
        }
      }
    }
    if (found.lines.size() > few) {
      found.lines.erase(found.lines.begin(), found.lines.begin() + static_cast<std::ptrdiff_t>(few));
      m_hooks.summary(std::move(found.lines));
    }

    m_until = std::max(*m_until, query.until);
    if (write) {
      remember(*m_until);
    }
    std::erase_if(m_past, passed);
    m_next = found.next;
    if (std::exchange(m_again, false)) {
      evaluate(m_now, *m_zone);
    }
  }

  void Reminders::changed(
      const std::vector<TimedLine>& appeared, Instant now, const std::chrono::time_zone& zone
  ) {
    for (const TimedLine& line : appeared) {
      const Instant instant = instantOf(line.at, zone);
      // A file from before a clock step back is stamped later than now; a time still ahead is never a past one.
      if (instant <= std::min<Instant>(std::chrono::floor<std::chrono::seconds>(line.written), now)
          && (!m_remembered || instant > *m_remembered)) {
        m_past.push_back(line);
      }
    }
    if (!m_shown.empty()) {
      std::vector<std::uint32_t> ids;
      std::vector<Reminder> shown;
      for (const auto& [id, line] : m_shown) {
        ids.push_back(id);
        shown.push_back(line);
      }
      m_hooks.stillOpen(std::move(shown), [this, ids](std::vector<std::optional<Reminder>> open) {
        for (std::size_t i = 0; i < ids.size() && i < open.size(); ++i) {
          const auto known = std::ranges::find(m_shown, ids[i], &std::pair<std::uint32_t, Reminder>::first);
          if (known == m_shown.end()) {
            continue;
          }
          if (open[i]) {
            known->second = std::move(*open[i]);
          } else {
            m_hooks.close(known->first);
            m_shown.erase(known);
          }
        }
      });
    }
    evaluate(now, zone);
  }

  std::optional<Reminder> Reminders::take(std::uint32_t id) {
    const auto known = std::ranges::find(m_shown, id, &std::pair<std::uint32_t, Reminder>::first);
    if (known == m_shown.end()) {
      return std::nullopt;
    }
    Reminder line = std::move(known->second);
    m_shown.erase(known);
    return line;
  }

  void Reminders::closeAll() {
    for (const auto& [id, line] : m_shown) {
      m_hooks.close(id);
    }
    m_shown.clear();
  }

  void Reminders::remember(Instant until) {
    if (m_remembered != until) {
      m_hooks.remember(until);
      m_remembered = until;
    }
  }

} // namespace note_reminders
