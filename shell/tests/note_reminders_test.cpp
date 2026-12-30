// Note reminders over real note files and a simulated clock: random edits, ticks, moves, deletes, suspends, clock
// steps, restarts and crashes. Each due open line reminds at least once, twice only after a crash between the
// notification and the write, and not at all when it was ticked before its time.
#include "calendar/note_reminders.h"
#include "tests/test_main.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <print>
#include <random>
#include <set>
#include <source_location>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

  namespace fs = std::filesystem;
  using namespace std::chrono;
  using desk::notes::Index;
  using desk::notes::LocalTime;
  using desk::notes::Store;
  using desk::notes::TimedLine;
  using note_reminders::Instant;
  using note_reminders::Reminder;
  using note_reminders::Reminders;

  std::uint64_t g_seed = 0;
  int g_step = 0;

  void check(bool ok, const std::string& what, std::source_location at = std::source_location::current()) {
    if (ok) {
      return;
    }
    std::println(stderr, "{}:{}: seed {} step {}: {}", at.file_name(), at.line(), g_seed, g_step, what);
    std::exit(EXIT_FAILURE);
  }

  const time_zone& berlin() { return *locate_zone("Europe/Berlin"); }

  Instant instantAt(LocalTime at) { return berlin().to_sys(at, choose::earliest); }

  LocalTime wallAt(Instant t) { return floor<minutes>(berlin().to_local(t)); }

  Instant utc(year_month_day date, int hour, int minute = 0) {
    return sys_days(date) + hours(hour) + minutes(minute);
  }

  struct Line {
    std::string token; // names the line across edits and moves
    std::optional<LocalTime> at;
    bool check = true;
    bool done = false;
  };

  struct NoteFile {
    fs::path path; // below the Notes folder
    std::vector<Line> lines;
  };

  using Key = std::pair<std::string, LocalTime>;

  struct Crash {};

  // The files, the engine with its hooks, and what the notifications showed.
  struct World {
    fs::path root;
    Instant now;
    std::vector<NoteFile> notes;
    std::unique_ptr<Index> index;
    std::unique_ptr<Store> store;
    std::unique_ptr<Reminders> engine;
    std::optional<Instant> persisted;

    std::vector<std::pair<note_reminders::Query, std::function<void(note_reminders::Due)>>> pending;
    std::map<std::uint32_t, Reminder> shown;
    std::vector<Reminder> log; // every reminder, notified or counted in a summary
    std::vector<std::size_t> summaries;
    std::uint32_t lastId = 0;
    std::function<void()> onNotify;
    std::function<void()> onRemember;

    explicit World(const fs::path& base, Instant start) : root(base), now(start) {
      fs::remove_all(root);
      fs::create_directories(root);
    }
    ~World() { fs::remove_all(root); }

    void write(NoteFile& note) {
      std::string text = "# " + note.path.stem().string() + "\n\n";
      for (const Line& line : note.lines) {
        text += line.check ? (line.done ? "- [x] " : "- [ ] ") : "";
        text += "Do " + line.token;
        if (line.at) {
          text += std::format(" @{:%F %R}", *line.at);
        }
        text += "\n";
      }
      fs::create_directories((root / note.path).parent_path());
      std::ofstream(root / note.path, std::ios::binary | std::ios::trunc) << text;
      stamp(note.path);
    }

    // The file's time is the simulated clock's.
    void stamp(const fs::path& note) { fs::last_write_time(root / note, clock_cast<file_clock>(now)); }

    void openIndex() {
      index = std::make_unique<Index>(root, fs::path(), Index::Holds::Marks);
      store = std::make_unique<Store>(root, [this](const fs::path& note, std::string_view id) {
        return index->isCopy(note, id);
      });
      const std::atomic<bool> cancel{false};
      (void)index->refresh(cancel);
    }

    void start() {
      openIndex();
      pending.clear();
      shown.clear();
      engine = std::make_unique<Reminders>(
          Reminders::Hooks{
              .due =
                  [this](note_reminders::Query query, std::function<void(note_reminders::Due)> reply) {
                    pending.emplace_back(std::move(query), std::move(reply));
                  },
              .stillOpen =
                  [this](std::vector<Reminder> open, std::function<void(std::vector<std::optional<Reminder>>)> reply) {
                    reply(note_reminders::stillOpen(*index, *store, open));
                  },
              .notify =
                  [this](const Reminder& line) {
                    log.push_back(line);
                    shown.emplace(++lastId, line);
                    if (onNotify) {
                      onNotify();
                    }
                    return lastId;
                  },
              .summary =
                  [this](std::vector<Reminder> more) {
                    summaries.push_back(more.size());
                    log.insert(log.end(), more.begin(), more.end());
                  },
              .close = [this](std::uint32_t id) { shown.erase(id); },
              .remember =
                  [this](Instant until) {
                    if (onRemember) {
                      onRemember();
                    }
                    persisted = until;
                  },
          },
          persisted
      );
    }

    void stop() {
      engine.reset();
      pending.clear();
      shown.clear();
    }

    // The worker answers what was asked, in order.
    void deliver() {
      while (!pending.empty()) {
        auto [query, reply] = std::move(pending.front());
        pending.erase(pending.begin());
        reply(note_reminders::due(*index, *store, query));
      }
    }

    void evaluate() {
      engine->evaluate(now, berlin());
      deliver();
    }

    // What the watcher does after writes.
    void sync() {
      const std::atomic<bool> cancel{false};
      std::vector<TimedLine> appeared;
      if (index->refresh(cancel, {}, &appeared)) {
        engine->changed(appeared, now, berlin());
      }
    }

    void settleChange() {
      sync();
      deliver();
    }

    std::size_t count(const std::string& words) const {
      return static_cast<std::size_t>(std::ranges::count(log, words, &Reminder::words));
    }
  };

  void scenarios(const fs::path& base) {
    const auto day = 2026y / 6 / 10;
    const Instant eight = utc(day, 6); // 08:00 in Berlin
    const auto wall = [&](int hour, int minute = 0) { return LocalTime(local_days(day) + hours(hour) + minutes(minute)); };

    {
      World world(base / "first", eight);
      world.notes = {{"Plan.md", {{.token = "past", .at = wall(7)}, {.token = "soon", .at = wall(9), .check = false},
                                  {.token = "ticked", .at = wall(9), .done = true}, {.token = "dayOnly"}}}};
      world.write(world.notes[0]);
      std::ofstream(world.root / "Plan.md", std::ios::app) << "- [ ] Do date @2026-06-10\n";
      world.stamp("Plan.md");
      world.start();
      world.evaluate();
      check(world.log.empty() && world.persisted == eight, "the first start reminds of nothing past and remembers now");
      check(world.engine->nextWake() == utc(day, 7), "the next wake is the next line's time");
      world.now = utc(day, 7);
      world.evaluate();
      world.evaluate();
      check(world.log.size() == 1 && world.log[0].words == "Do soon" && world.log[0].title == "Plan"
                && !world.log[0].check && world.log[0].at == wall(9),
            "a plain timed line reminds once, a ticked one and a day alone never");
      check(world.persisted == utc(day, 7), "the time is written after the notification");

      world.now = utc(day, 8);
      world.notes[0].lines.push_back({.token = "late", .at = wall(8)});
      world.write(world.notes[0]);
      world.settleChange();
      check(world.count("Do late") == 0, "a time set in the past does not remind");
      world.stop();
      world.start();
      world.evaluate();
      check(world.count("Do late") == 0 && world.log.size() == 1, "nor after a restart");

      world.notes[0].lines.push_back({.token = "moved", .at = wall(10, 30)});
      world.write(world.notes[0]);
      world.settleChange();
      world.now = utc(day, 8, 30);
      world.evaluate();
      check(world.count("Do moved") == 1, "a time set ahead reminds");
      world.notes[0].lines.back().at = wall(11);
      world.write(world.notes[0]);
      world.settleChange();
      check(world.shown.empty(), "a moved time takes its notification away");
      world.now = utc(day, 9);
      world.evaluate();
      check(world.count("Do moved") == 2, "a time moved ahead reminds again");
    }

    {
      World world(base / "ticked", eight);
      world.notes = {{"Plan.md", {{.token = "a", .at = wall(9)}}}};
      world.write(world.notes[0]);
      world.start();
      world.evaluate();
      world.notes[0].lines[0].done = true;
      world.write(world.notes[0]);
      world.settleChange();
      world.now = utc(day, 7, 30);
      world.notes[0].lines[0].done = false;
      world.write(world.notes[0]);
      world.settleChange();
      check(world.log.empty(), "ticked before its time, or unticked after it: no reminder");
    }

    {
      World world(base / "many", eight);
      world.notes = {{"Plan.md", {}}};
      for (const int minute : {50, 10, 40, 20, 30}) {
        world.notes[0].lines.push_back({.token = std::format("m{}", minute), .at = wall(8, minute)});
      }
      world.write(world.notes[0]);
      world.start();
      world.evaluate();
      world.now = utc(day, 12);
      world.evaluate();
      check(world.shown.size() == 3 && world.summaries == std::vector<std::size_t>{2}
                && world.shown.begin()->second.words == "Do m10",
            "after a long time off: the three soonest and one line for the rest");

      world.notes[0].lines[1].done = true; // m10
      world.write(world.notes[0]);
      world.settleChange();
      check(world.shown.size() == 2, "a ticked line takes its notification away");
      world.notes[0].lines[3].token = "m20b"; // m20, reworded
      world.write(world.notes[0]);
      world.settleChange();
      check(world.shown.size() == 2, "a reworded line keeps its notification");

      fs::create_directories(world.root / "Work");
      fs::rename(world.root / "Plan.md", world.root / "Work" / "Launch.md");
      world.notes[0].path = "Work/Launch.md";
      world.settleChange();
      check(world.shown.size() == 2, "a renamed note keeps its notifications");
      check(world.log.size() == 5, "a renamed note reminds of nothing again");

      const auto first = world.shown.begin()->first;
      const auto taken = world.engine->take(first);
      check(taken && taken->words == "Do m20b" && taken->path == "Work/Launch.md" && !world.engine->take(first),
            "an action takes its line once, with the name its note has now");
      world.shown.erase(first);

      world.notes[0].lines.erase(world.notes[0].lines.begin() + 4); // m30
      world.write(world.notes[0]);
      world.settleChange();
      check(world.shown.empty(), "a removed line takes its notification away");

      world.notes[0].lines.push_back({.token = "again", .at = wall(15)});
      world.write(world.notes[0]);
      world.settleChange();
      world.now = utc(day, 13);
      world.evaluate();
      check(world.shown.size() == 1, "shown");
      check(world.store->remove("Work/Launch.md").has_value(), "delete");
      world.settleChange();
      check(world.shown.empty(), "a deleted note takes its notifications away");
    }

    {
      World world(base / "clock", utc(2030y / 1 / 1, 0));
      world.notes = {{"Plan.md", {{.token = "a", .at = wall(9)}}}};
      world.write(world.notes[0]);
      world.start();
      world.evaluate();
      world.now = eight;
      check(world.engine->wants(world.now), "a clock set back is looked at");
      world.evaluate();
      check(world.persisted == eight, "a time more than a day ahead was a wrong clock: now");
      world.now = utc(day, 7);
      world.evaluate();
      check(world.count("Do a") == 1, "and the line reminds");
    }

    {
      check(instantAt(LocalTime(local_days(2026y / 3 / 29) + 2h + 30min)) == utc(2026y / 3 / 29, 1),
            "a time the clock skips reminds at the next one that exists");
      check(instantAt(LocalTime(local_days(2026y / 10 / 25) + 2h + 30min)) == utc(2026y / 10 / 25, 0, 30),
            "a time that comes twice reminds at the first");
      World world(base / "gap", utc(2026y / 3 / 29, 0, 30)); // 01:30, before the gap
      world.notes = {{"Plan.md", {{.token = "a", .at = LocalTime(local_days(2026y / 3 / 29) + 2h + 30min)}}}};
      world.write(world.notes[0]);
      world.start();
      world.evaluate();
      check(world.engine->nextWake() == utc(2026y / 3 / 29, 1), "the skipped time wakes at the gap's end");
      world.now = utc(2026y / 3 / 29, 1);
      world.evaluate();
      check(world.count("Do a") == 1, "a skipped time reminds");
    }
  }

  // What one (line, time) may and must have done.
  struct Duty {
    bool allowed = false; // it was open at its time, set ahead or while the shell was off
    bool required = false;
    std::size_t repeats = 0; // crashes and clock corrections that let it remind again
  };

  struct Model {
    World world;
    std::mt19937 random;
    Instant water; // lines up to here are never due
    int token = 0;
    int names = 0;
    std::set<Key> unsaved; // reminded and not yet written
    std::map<Key, Duty> duties;
    // Each line's current day and time while open, and how it was set.
    struct Armed {
      LocalTime at;
      bool ahead = false;
      bool offline = false;
      Instant water;
    };
    std::map<std::string, Armed> armed;
    std::size_t reminded = 0;
    std::size_t crashes = 0;

    Model(const fs::path& base, std::uint64_t seed)
        : world(base, seed % 2 == 0 ? utc(2026y / 3 / 28, 20) : utc(2026y / 10 / 24, 20)),
          random(static_cast<std::mt19937::result_type>(seed)), water(world.now) {
      for (int i = 0; i < 3; ++i) {
        world.notes.push_back({.path = std::format("Note {}.md", ++names), .lines = {}});
        world.write(world.notes.back());
      }
      crashing = false;
      start();
      crashing = true;
    }

    bool crashing = true;

    int pick(int count) { return static_cast<int>(random() % static_cast<std::uint32_t>(count)); }

    bool deleted(const NoteFile& note) const { return *note.path.begin() == ".deleted"; }

    // The clock and the files as they are now decide what may and must fire.
    void observe() {
      for (const auto& [name, line] : armed) {
        if (instantAt(line.at) <= world.now && (line.ahead || line.offline)) {
          duties[{name, line.at}].allowed = true;
        }
      }
    }

    void rearm() {
      std::map<std::string, Armed> next;
      for (const NoteFile& note : world.notes) {
        for (const Line& line : note.lines) {
          const std::string name = "Do " + line.token;
          if (deleted(note) || line.done || !line.at) {
            continue;
          }
          const auto known = armed.find(name);
          if (known != armed.end() && known->second.at == *line.at) {
            next.emplace(name, known->second);
          } else {
            next.emplace(
                name, Armed{*line.at, instantAt(*line.at) > world.now, world.engine == nullptr, water}
            );
          }
        }
      }
      armed = std::move(next);
      observe();
    }

    void start() {
      world.onNotify = [this] {
        maybeCrash();
      };
      world.onRemember = [this] {
        maybeCrash();
        unsaved.clear();
      };
      world.start();
      evaluate();
    }

    void maybeCrash() {
      if (crashing && pick(25) == 0) {
        throw Crash{};
      }
    }

    // Checks each new reminder against what was allowed.
    void account() {
      for (; reminded < world.log.size(); ++reminded) {
        const Reminder& line = world.log[reminded];
        const Key key{line.words, line.at};
        const Duty& duty = duties[key];
        const auto times = static_cast<std::size_t>(std::ranges::count_if(
            world.log.begin(), world.log.begin() + static_cast<std::ptrdiff_t>(reminded) + 1,
            [&](const Reminder& other) { return other.words == line.words && other.at == line.at; }
        ));
        check(duty.allowed, std::format("{} @{:%F %R} reminded and may not", line.words, line.at));
        check(times <= 1 + duty.repeats, std::format("{} @{:%F %R} reminded {} times", line.words, line.at, times));
        unsaved.insert(key);
      }
    }

    void evaluate() {
      water = std::max(water, world.now);
      world.evaluate();
      account();
    }

    // Every line open past its time, set ahead of everything done, has reminded once the engine is level.
    void settle() {
      evaluate();
      for (const auto& [name, line] : armed) {
        const Instant at = instantAt(line.at);
        if (at <= world.now && line.ahead && at > line.water) {
          const Key key{name, line.at};
          check(std::ranges::any_of(world.log, [&](const Reminder& r) { return r.words == name && r.at == line.at; }),
                std::format("{} @{:%F %R} is due and did not remind (instant {:%F %R} now {:%F %R} set at {:%F %R} water {:%F %R} persisted {:%F %R} offline {})", name, line.at, at, world.now, line.water, water, world.persisted.value_or(Instant{}), line.offline));
        }
      }
      // A shown notification stands for a line that is still open at that time.
      for (const auto& [id, line] : world.shown) {
        const auto known = armed.find(line.words);
        check(known != armed.end() && known->second.at == line.at, "a notification outlived its line: " + line.words);
      }
    }

    void deliverSome() {
      if (world.engine != nullptr && pick(2) == 0) {
        world.deliver();
        account();
      }
    }

    void changed() {
      rearm();
      if (world.engine != nullptr) {
        water = std::max(water, world.now);
        world.sync();
        account();
        deliverSome();
      }
    }

    LocalTime someTime() {
      const int far = pick(10) == 0 ? pick(4) * 24 * 60 : 0;
      return wallAt(world.now) + minutes(pick(480) - 180 + far);
    }

    std::pair<NoteFile*, Line*> someLine() {
      std::vector<std::pair<NoteFile*, Line*>> lines;
      for (NoteFile& note : world.notes) {
        for (Line& line : note.lines) {
          if (!deleted(note)) {
            lines.emplace_back(&note, &line);
          }
        }
      }
      return lines.empty() ? std::pair<NoteFile*, Line*>{} : lines[static_cast<std::size_t>(pick(static_cast<int>(lines.size())))];
    }

    void advance(minutes by) {
      world.now += by;
      observe();
      if (world.engine != nullptr) {
        settle();
      }
    }

    void crash() {
      account();
      ++crashes;
      for (const Key& key : unsaved) {
        ++duties[key].repeats;
      }
      unsaved.clear();
      // What was set in the past and not yet written is forgotten with the process.
      for (const auto& [name, line] : armed) {
        if (!world.persisted || instantAt(line.at) > *world.persisted) {
          duties[{name, line.at}].allowed |= instantAt(line.at) <= world.now;
        }
      }
      world.stop();
    }

    void step() {
      observe();
      deliverSome();
      const int what = pick(20);
      auto [note, line] = someLine();
      if (what < 4) {
        std::vector<NoteFile*> live;
        for (NoteFile& file : world.notes) {
          if (!deleted(file)) {
            live.push_back(&file);
          }
        }
        if (!live.empty()) {
          NoteFile& into = *live[static_cast<std::size_t>(pick(static_cast<int>(live.size())))];
          into.lines.push_back({.token = std::format("t{}z", ++token), .at = someTime(), .check = pick(4) != 0});
          world.write(into);
          changed();
        }
      } else if (what == 4 && line != nullptr && line->check) {
        line->done = !line->done;
        world.write(*note);
        changed();
      } else if (what == 5 && line != nullptr) {
        line->at = pick(6) == 0 ? std::nullopt : std::optional(someTime());
        world.write(*note);
        changed();
      } else if (what == 6 && line != nullptr) {
        note->lines.erase(note->lines.begin() + (line - note->lines.data()));
        world.write(*note);
        changed();
      } else if (what == 7) {
        NoteFile& file = world.notes[static_cast<std::size_t>(pick(static_cast<int>(world.notes.size())))];
        if (world.index == nullptr || world.engine == nullptr) {
          return;
        }
        const auto moved = deleted(file) ? world.store->restore(file.path) : world.store->remove(file.path);
        check(moved.has_value(), "delete or restore " + file.path.string());
        file.path = *moved;
        world.stamp(file.path);
        changed();
      } else if (what == 8 && note != nullptr) {
        const fs::path to = fs::path(pick(2) == 0 ? "Work" : "") / std::format("Note {}.md", ++names);
        fs::create_directories((world.root / to).parent_path());
        fs::rename(world.root / note->path, world.root / to);
        note->path = to;
        changed();
      } else if (what < 13) {
        advance(minutes(1 + pick(20)));
      } else if (what == 13) {
        advance(minutes(60 + pick(30 * 60))); // a suspend
      } else if (what == 14 && world.engine != nullptr) {
        world.now -= minutes(pick(4) == 0 ? 25 * 60 + pick(600) : pick(120)); // a clock step back
        observe();
        if (water - world.now > 24h) {
          // A corrected clock: everything from now on is ahead again.
          water = world.now;
          for (auto& [key, duty] : duties) {
            duty.repeats += 1;
          }
          for (auto& [name, set] : armed) {
            set.ahead = instantAt(set.at) > world.now;
            set.water = world.now;
          }
        }
        // A crash here would leave the correction unwritten: then it is one only if seen again within its day.
        crashing = false;
        settle();
        crashing = true;
      } else if (what == 15) {
        if (world.engine != nullptr) {
          if (pick(2) == 0) {
            crash();
          } else {
            world.deliver();
            account();
            world.stop();
          }
        }
      } else if (what == 16 && world.engine == nullptr) {
        start();
        settle();
      } else if (what == 17 && world.engine != nullptr && !world.shown.empty()) {
        act();
      } else if (world.engine != nullptr) {
        settle();
      }
    }

    // Done or In an hour on a shown notification, as the monitor does them.
    void act() {
      world.deliver();
      account();
      if (world.shown.empty()) {
        return;
      }
      auto it = world.shown.begin();
      std::advance(it, pick(static_cast<int>(world.shown.size())));
      const std::uint32_t id = it->first;
      const std::optional<Reminder> taken = world.engine->take(id);
      if (!taken) {
        return; // dropped from the shown ones for newer
      }
      world.shown.erase(id);
      const bool tick = taken->check && pick(2) == 0;
      const LocalTime later = wallAt(world.now + 1h);
      const auto result = tick
          ? world.store->edit(taken->path, desk::notes::CheckLine{taken->line, true})
          : world.store->edit(
                taken->path,
                desk::notes::RetimeLine{
                    taken->line, {year_month_day(floor<days>(later)), later - floor<days>(later)}
                }
            );
      check(result.has_value(), "the action finds its line");
      for (NoteFile& note : world.notes) {
        for (Line& line : note.lines) {
          if (note.path == taken->path && "Do " + line.token == taken->words) {
            line.done = tick;
            line.at = tick ? line.at : std::optional(later);
          }
        }
      }
      world.stamp(taken->path);
      changed();
    }

    void finish() {
      if (world.engine == nullptr) {
        start();
      }
      advance(minutes(10 * 24 * 60));
    }
  };

  void randomly(const fs::path& base) {
    std::uint64_t first = 1;
    std::uint64_t last = 200;
    if (const char* only = std::getenv("REMINDERS_SEED"); only != nullptr) {
      first = last = std::strtoull(only, nullptr, 10);
    }
    std::size_t reminders = 0;
    std::size_t crashes = 0;
    for (g_seed = first; g_seed <= last; ++g_seed) {
      Model model(base / "random", g_seed);
      for (g_step = 0; g_step < 200; ++g_step) {
        try {
          model.step();
        } catch (const Crash&) {
          model.crash();
        }
      }
      // The last checks run without crashes.
      model.crashing = false;
      model.finish();
      reminders += model.world.log.size();
      crashes += model.crashes;
    }
    std::println("note reminders: {} seeds of 200 steps, {} reminders, {} crashes", last - first + 1, reminders, crashes);
  }

} // namespace

TEST_MAIN(note_reminders) {
  // In memory: the store syncs every write, and thousands of syncs on a busy disk outlast the time limit.
  std::error_code error;
  const fs::path memory = "/dev/shm";
  const fs::path base = (fs::is_directory(memory, error) ? memory : fs::temp_directory_path())
      / ("note-reminders-" + std::to_string(getpid()));
  scenarios(base);
  randomly(base);
  fs::remove_all(base);
  return 0;
}
