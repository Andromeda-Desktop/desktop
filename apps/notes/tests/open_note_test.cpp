// Random typing, leaving, failing writes, late replies, outside changes and closing against the real Store.
#include "library.h"
#include "open_note.h"

#include "notes/note.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace fs = std::filesystem;
using desk::notes::Failure;
using notes::Jobs;
using notes::OpenNotes;
using notes::SessionId;

namespace {

  int g_failures = 0;
  unsigned g_seed = 0;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      std::fprintf(stderr, "seed %u: FAIL: %s\n", g_seed, what.c_str());
      ++g_failures;
    }
  }

  std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  struct Open {
    fs::path path;
  };
  struct NewNote {};
  // A file event; `to` is set for a rename, which the library confirms before it reports it.
  struct FileEvent {
    fs::path path;
    fs::path to{};
  };
  struct Confirm {
    FileEvent event;
  };
  using Work = std::variant<notes::Job, Open, NewNote, Confirm>;

  struct Reply {
    notes::Job job{};
    std::expected<std::string, Failure> text{};
    std::expected<desk::notes::Document, Failure> document{};
    std::expected<fs::path, Failure> path{};
    std::expected<bool, Failure> discarded{};
    bool opening = false;
    bool making = false;
    fs::path opened;
    FileEvent renamed{};
  };

  struct World {
    fs::path root;
    desk::notes::Store store;
    std::mt19937 random;
    std::string page;
    bool pageEditable = false;
    OpenNotes notes;
    std::deque<Work> work;
    std::deque<Reply> replies;
    std::deque<FileEvent> events;
    std::set<SessionId> timers;
    std::set<std::string> typed; // lines that must end up in a file
    std::set<std::string> excused;
    std::map<std::string, std::string> ids; // front matter id -> the note it is
    std::set<fs::path> vacated; // names the window's own renames left free
    bool failures = true;
    bool broken = false; // every write fails
    int blocked = 0;
    int counter = 0;
    int owners = 3;

    World(const fs::path& folder, unsigned seed)
        : root(folder), store(folder, [](const fs::path&, std::string_view) { return false; }), random(seed),
          notes([this] { return page; }) {}

    int roll(int below) { return std::uniform_int_distribution<int>(0, below - 1)(random); }

    std::vector<fs::path> files(bool withDeleted) const {
      std::vector<fs::path> found;
      for (const auto& entry : fs::recursive_directory_iterator(root)) {
        const fs::path relative = entry.path().lexically_relative(root);
        if (!entry.is_regular_file() || relative.extension() != ".md" || relative.filename().string().front() == '.') {
          continue;
        }
        if (!withDeleted && *relative.begin() == ".deleted") {
          continue;
        }
        found.push_back(relative);
      }
      std::ranges::sort(found);
      return found;
    }

    void apply(Jobs jobs) {
      for (notes::Job& job : jobs) {
        if (auto* timer = std::get_if<notes::TimerJob>(&job)) {
          timers.insert(timer->id);
        } else if (auto* adopt = std::get_if<notes::AdoptJob>(&job)) {
          page = std::move(adopt->body);
        } else if (std::holds_alternative<notes::ReshowJob>(job)) {
          showInPage();
        } else if (std::holds_alternative<notes::BlockedJob>(job)) {
          ++blocked;
        } else {
          work.emplace_back(std::move(job));
        }
      }
      if (notes.shownPath() == nullptr) {
        page.clear();
        pageEditable = false;
      }
    }

    void showInPage() {
      page = notes.shownBody();
      pageEditable = notes.shownEditable();
    }

    void open(const fs::path& path, std::string text, bool made) {
      const bool editable = *path.begin() != ".deleted" && desk::notes::editable(text);
      Jobs jobs = notes.show(path, std::move(text), editable, made);
      showInPage();
      apply(std::move(jobs));
    }

    void run() {
      if (work.empty()) {
        return;
      }
      Work next = std::move(work.front());
      work.pop_front();
      Reply reply;
      if (const Open* open = std::get_if<Open>(&next)) {
        reply.opening = true;
        reply.opened = open->path;
        if (const auto document = store.load(open->path)) {
          reply.text = document->text;
        } else {
          reply.text = std::unexpected(document.error());
        }
        replies.push_back(std::move(reply));
        return;
      }
      const bool fault = failures && roll(8) == 0;
      const Failure faulty = roll(2) == 0 ? Failure::Busy : Failure::Io;
      if (std::holds_alternative<NewNote>(next)) {
        reply.making = true;
        reply.document = fault || broken ? std::unexpected(Failure::Io) : store.create("", "");
        replies.push_back(std::move(reply));
        return;
      }
      if (const Confirm* confirm = std::get_if<Confirm>(&next)) {
        if (notes::noteGone(root, confirm->event.path)) {
          reply.renamed = confirm->event;
        } else {
          reply.renamed = {.path = confirm->event.path, .to = confirm->event.to};
          reply.opened = confirm->event.path;
        }
        replies.push_back(std::move(reply));
        return;
      }
      reply.job = std::get<notes::Job>(std::move(next));
      if (const auto* save = std::get_if<notes::SaveJob>(&reply.job)) {
        if (broken) {
          reply.text = std::unexpected(Failure::Io);
        } else if (fault) {
          reply.text = std::unexpected(faulty);
        } else if (const auto result = notes::saveNote(store, save->path, save->base, save->next)) {
          reply.text = result->text;
        } else {
          reply.text = std::unexpected(result.error());
        }
      } else if (const auto* beside = std::get_if<notes::BesideJob>(&reply.job)) {
        reply.document = fault || broken ? std::unexpected(broken ? Failure::Io : faulty)
                                         : store.create(beside->notebook, beside->text);
      } else if (const auto* discard = std::get_if<notes::DiscardJob>(&reply.job)) {
        reply.discarded = fault ? std::unexpected(faulty) : store.discardEmpty(discard->path, discard->made);
      } else if (const auto* load = std::get_if<notes::ReadJob>(&reply.job)) {
        if (fault) {
          reply.text = std::unexpected(faulty);
        } else if (const auto result = store.load(load->path)) {
          reply.text = result->text;
        } else {
          reply.text = std::unexpected(result.error());
        }
      } else if (const auto* follow = std::get_if<notes::FollowJob>(&reply.job)) {
        reply.path = fault ? std::unexpected(faulty) : store.followTitle(follow->path);
        if (reply.path && *reply.path != follow->path) {
          events.push_back({.path = follow->path, .to = *reply.path});
          vacated.insert(follow->path);
        }
      } else if (const auto* refile = std::get_if<notes::MoveJob>(&reply.job)) {
        reply.path = fault ? std::unexpected(faulty) : store.move(refile->path, refile->notebook);
      } else if (const auto* remove = std::get_if<notes::RemoveJob>(&reply.job)) {
        reply.path = fault ? std::unexpected(faulty) : store.remove(remove->path);
      }
      replies.push_back(std::move(reply));
    }

    void deliver() {
      if (replies.empty()) {
        return;
      }
      Reply reply = std::move(replies.front());
      replies.pop_front();
      if (reply.opening) {
        if (reply.text) {
          open(reply.opened, *reply.text, false);
        }
        return;
      }
      if (reply.making) {
        if (reply.document) {
          open(reply.document->path, reply.document->text, true);
        }
        return;
      }
      if (!reply.renamed.path.empty()) {
        // `opened` names the old file when it is still there: the rename is not reported.
        if (reply.opened.empty()) {
          apply(notes.renamed(reply.renamed.path, reply.renamed.to));
        }
        apply(notes.changed(reply.renamed.path));
        apply(notes.changed(reply.renamed.to));
        return;
      }
      if (const auto* discard = std::get_if<notes::DiscardJob>(&reply.job)) {
        apply(notes.discarded(discard->id, std::move(reply.discarded)));
      } else if (const auto* save = std::get_if<notes::SaveJob>(&reply.job)) {
        apply(notes.saved(save->id, std::move(reply.text)));
      } else if (const auto* beside = std::get_if<notes::BesideJob>(&reply.job)) {
        apply(notes.created(beside->id, std::move(reply.document)));
      } else if (const auto* load = std::get_if<notes::ReadJob>(&reply.job)) {
        apply(notes.read(load->id, std::move(reply.text)));
      } else if (const auto* follow = std::get_if<notes::FollowJob>(&reply.job)) {
        apply(notes.moved(follow->id, std::move(reply.path)));
      } else if (const auto* refile = std::get_if<notes::MoveJob>(&reply.job)) {
        apply(notes.moved(refile->id, std::move(reply.path)));
      } else if (const auto* remove = std::get_if<notes::RemoveJob>(&reply.job)) {
        apply(notes.removed(remove->id, std::move(reply.path)));
      }
    }

    void fire() {
      if (timers.empty()) {
        return;
      }
      auto at = timers.begin();
      std::advance(at, roll(static_cast<int>(timers.size())));
      const SessionId id = *at;
      timers.erase(at);
      apply(notes.timer(id));
    }

    // The note a text belongs to: the `noteN` of its heading.
    static std::string ownerOf(const std::string& text) {
      const std::size_t at = text.find("# note");
      if (at == std::string::npos) {
        return {};
      }
      std::size_t end = at + 6;
      while (end < text.size() && text[end] >= '0' && text[end] <= '9') {
        ++end;
      }
      return text.substr(at + 2, end - at - 2);
    }

    // The page takes input while it is editable, whatever the model thinks.
    void edit() {
      Jobs jobs = notes.edited();
      check(!notes.idle(), "an accepted edit was ignored");
      apply(std::move(jobs));
    }

    void type() {
      if (notes.shownPath() == nullptr || !pageEditable) {
        return;
      }
      if (page.empty() && notes.shownFresh()) {
        page = "# note" + std::to_string(++owners) + "\n";
      }
      const std::string owner = ownerOf(page);
      if (owner.empty()) {
        return;
      }
      const std::string line = "typed" + std::to_string(++counter) + "@" + owner + ";";
      if (!page.empty() && page.back() != '\n') {
        page += '\n';
      }
      page += line + "\n";
      typed.insert(line);
      edit();
      for (const notes::Unsaved& text : notes.unsaved()) {
        if (const auto id = idOf(text.text); id && text.path == *notes.shownPath()) {
          ids.emplace(*id, owner);
        }
      }
    }

    static std::optional<std::string> idOf(const std::string& text) { return desk::notes::Note::parse(text).field("id"); }

    void newNote() {
      if (!notes.shownFresh()) {
        work.emplace_back(NewNote{});
      }
    }

    void retitle() {
      if (notes.shownPath() == nullptr || !pageEditable) {
        return;
      }
      const std::string owner = ownerOf(page);
      const std::size_t at = page.find("# note");
      if (owner.empty() || at == std::string::npos) {
        return;
      }
      const std::size_t end = std::min(page.find('\n', at), page.size());
      page.replace(at, end - at, "# " + owner + " v" + std::to_string(++counter));
      edit();
    }

    void pick() {
      const std::vector<fs::path> all = files(true);
      if (all.empty()) {
        return;
      }
      const fs::path path = all[static_cast<std::size_t>(roll(static_cast<int>(all.size())))];
      if (notes.holds(path)) {
        Jobs jobs = notes.show(path, {}, true);
        showInPage();
        apply(std::move(jobs));
      } else {
        work.emplace_back(Open{path});
      }
    }

    void outside() {
      const std::vector<fs::path> all = files(false);
      if (all.empty()) {
        return;
      }
      const fs::path path = all[static_cast<std::size_t>(roll(static_cast<int>(all.size())))];
      const std::string text = slurp(root / path);
      const int kind = roll(14);
      if (kind == 0) {
        // Lines an outside program deletes with the file are not the window's to keep.
        for (const std::string& line : typed) {
          if (text.find(line) != std::string::npos) {
            excused.insert(line);
          }
        }
        fs::remove(root / path);
      } else if (kind == 1) {
        std::ofstream(root / path, std::ios::binary | std::ios::app) << "\xff\n";
      } else if (kind == 2) {
        std::string repaired = text;
        for (std::size_t at = repaired.find("\xff\n"); at != std::string::npos; at = repaired.find("\xff\n")) {
          repaired.erase(at, 2);
        }
        std::ofstream(root / path, std::ios::binary) << repaired;
      } else if (kind == 3) {
        const fs::path to = path.parent_path() / ("moved" + std::to_string(++counter) + ".md");
        fs::rename(root / path, root / to);
        events.push_back({.path = path, .to = to});
        return;
      } else if (kind < 6) {
        // Another note takes a name the window's rename has left free, perhaps before that rename is read.
        for (const fs::path& name : vacated) {
          if (!fs::exists(root / name)) {
            // With an id of its own, as every note this app or a synced device writes has one.
            ++owners;
            std::ofstream(root / name, std::ios::binary) << "---\nid: other" << owners << "\n---\n# note" << owners << "\n";
            events.push_back({.path = name});
            break;
          }
        }
        return;
      } else {
        const std::string owner = ownerOf(text);
        if (owner.empty()) {
          return;
        }
        const std::string line = "outside" + std::to_string(++counter) + "@" + owner + ";";
        std::ofstream(root / path, std::ios::binary | std::ios::app)
            << (text.ends_with('\n') ? "" : "\n") << line << "\n";
        typed.insert(line);
      }
      events.push_back({.path = path});
    }

    void event() {
      if (events.empty()) {
        return;
      }
      const FileEvent next = events.front();
      events.pop_front();
      if (next.to.empty()) {
        apply(notes.changed(next.path));
      } else {
        work.emplace_back(Confirm{next});
      }
    }

    void act() {
      if (notes.shownPath() == nullptr || *notes.shownPath()->begin() == ".deleted") {
        return;
      }
      const fs::path path = *notes.shownPath();
      if (roll(2) == 0) {
        apply(notes.move(path, roll(3) == 0 ? "" : roll(2) == 0 ? "one" : "two"));
      } else if (roll(3) == 0) {
        apply(notes.remove(path));
      }
    }

    void step() {
      const int kind = roll(100);
      if (kind < 22) {
        type();
      } else if (kind < 25) {
        retitle();
      } else if (kind < 45) {
        run();
      } else if (kind < 65) {
        deliver();
      } else if (kind < 71) {
        pick();
      } else if (kind < 75) {
        newNote();
      } else if (kind < 81) {
        outside();
      } else if (kind < 87) {
        event();
      } else if (kind < 93) {
        fire();
      } else if (kind < 96) {
        apply(notes.flush());
      } else if (kind < 99) {
        act();
      } else {
        apply(notes.hide());
      }
      if (notes.shownPath() != nullptr) {
        check(pageEditable == notes.shownEditable(), "the page and the note differ on editability");
      }
    }

    // Stops the faults and lets every job, reply, event and timer happen.
    bool drain() {
      failures = false;
      for (int turn = 0; turn < 5000; ++turn) {
        if (work.empty() && replies.empty() && events.empty() && timers.empty()) {
          return true;
        }
        run();
        deliver();
        event();
        fire();
      }
      return false;
    }

    std::map<fs::path, std::string> disk() const {
      std::map<fs::path, std::string> found;
      for (const fs::path& path : files(true)) {
        found.emplace(path, slurp(root / path));
      }
      return found;
    }

    void checkFiles(const std::string& when) {
      const auto all = disk();
      for (const std::string& line : typed) {
        const bool present =
            std::ranges::any_of(all, [&](const auto& file) { return file.second.find(line) != std::string::npos; });
        check(present || excused.contains(line), when + ": lost " + line);
      }
      for (const auto& [path, text] : all) {
        std::string owner = ownerOf(text);
        // A merge can drop the heading; the id still says whose file it is.
        if (const auto id = idOf(text); owner.empty() && id && ids.contains(*id)) {
          owner = ids.at(*id);
        }
        for (std::size_t at = text.find('@'); at != std::string::npos; at = text.find('@', at + 1)) {
          const std::size_t end = text.find(';', at);
          if (end != std::string::npos) {
            const std::string meant = text.substr(at + 1, end - at - 1);
            check(meant == owner, when + ": a line of " + meant + " is in " + path.string() + " of " + owner);
          }
        }
      }
    }
  };

  // A close while the file event of the window's own write is being read: the note still takes its title's name.
  void closeWhileReading(const fs::path& base) {
    g_seed = 0;
    const fs::path folder = base / "close-while-reading";
    fs::create_directories(folder);
    World world(folder, 0);
    world.failures = false;
    check(world.store.create("", "# note1\n").has_value(), "create");
    const fs::path path = world.files(false).front();
    world.pick();
    world.run();
    world.deliver();
    world.page = "# renamed\n";
    world.apply(world.notes.edited());
    world.apply(world.notes.flush());
    world.run();
    world.apply(world.notes.changed(path));
    world.deliver();
    world.apply(world.notes.close());
    for (int turn = 0; turn < 20 && !world.notes.idle(); ++turn) {
      world.run();
      world.deliver();
    }
    check(world.notes.idle(), "close never finished");
    check(world.files(false) == std::vector<fs::path>{"renamed.md"}, "a closed note kept its old name");
  }

  // A world with one note, shown, and no random faults.
  fs::path openOne(World& world) {
    world.failures = false;
    check(world.store.create("", "# note1\n").has_value(), "create");
    world.pick();
    world.run();
    world.deliver();
    return world.files(false).front();
  }

  void step(World& world) {
    world.run();
    world.deliver();
  }

  // The page follows the file between read-only and editable, so no accepted edit is ignored.
  void editability(const fs::path& base) {
    const fs::path folder = base / "editability";
    fs::create_directories(folder);
    World world(folder, 0);
    const fs::path path = openOne(world);
    const std::string clean = slurp(folder / path);

    std::ofstream(folder / path, std::ios::binary | std::ios::app) << "\xff\n";
    world.apply(world.notes.changed(path));
    step(world);
    check(!world.notes.shownEditable() && !world.pageEditable, "a note that cannot be merged stayed editable");

    std::ofstream(folder / path, std::ios::binary) << clean << "back\n";
    world.apply(world.notes.changed(path));
    step(world);
    check(world.notes.shownEditable() && world.pageEditable, "a repaired note stayed read-only");
    world.type();
    world.apply(world.notes.close());
    world.drain();
    world.checkFiles("after the repair");
  }

  // A new note left empty goes for good; nothing that was ever something else does.
  void emptyNotes(const fs::path& base) {
    const fs::path folder = base / "empty-notes";
    fs::create_directories(folder);
    World world(folder, 0);
    const fs::path first = openOne(world);
    const auto make = [&world] {
      world.newNote();
      step(world);
      const fs::path* shown = world.notes.shownPath();
      return shown != nullptr ? *shown : fs::path();
    };
    const auto leave = [&world, &first] {
      world.apply(world.notes.hide());
      world.drain();
      world.work.emplace_back(Open{first});
      step(world);
    };

    fs::path note = make();
    check(world.notes.shownFresh(), "a new note is not fresh");
    leave();
    check(world.files(true) == std::vector<fs::path>{first}, "an empty new note was not discarded for good");

    note = make();
    world.page = "x";
    world.edit();
    world.page.clear();
    world.edit();
    leave();
    check(fs::exists(folder / note) || world.files(false).size() == 2, "a note that held text was discarded");
    for (const fs::path& other : world.files(false)) {
      if (other != first) {
        fs::remove(folder / other);
      }
    }

    note = make();
    std::ofstream(folder / note, std::ios::binary | std::ios::app) << "from outside\n";
    leave();
    check(fs::exists(folder / note), "a note another program wrote into was discarded");
    fs::remove(folder / note);

    const auto old = world.store.create("", "");
    check(old.has_value(), "create");
    world.work.emplace_back(Open{old->path});
    step(world);
    check(!world.notes.shownFresh(), "an existing empty note is fresh");
    leave();
    check(fs::exists(folder / old->path), "an existing empty note was discarded");
    fs::remove(folder / old->path);

    note = make();
    world.apply(world.notes.move(note, "one"));
    world.drain();
    leave();
    check(world.files(true) == std::vector<fs::path>{first}, "a moved empty new note was not discarded");

    // Typed while the discard is under way.
    note = make();
    world.apply(world.notes.hide());
    Jobs jobs = world.notes.show(note, {}, true);
    world.showInPage();
    world.apply(std::move(jobs));
    world.type();
    world.drain();
    world.checkFiles("typed while discarding");

    note = make();
    world.apply(world.notes.close());
    world.drain();
    check(world.notes.idle() && !fs::exists(folder / note), "closing kept an empty new note");
  }

  // A move or delete of a note that cannot be written is refused at once, not held back.
  void blockedActions(const fs::path& base) {
    const fs::path folder = base / "blocked";
    fs::create_directories(folder);
    World world(folder, 0);
    const fs::path path = openOne(world);

    world.broken = true;
    world.type();
    world.apply(world.notes.move(path, "one"));
    check(world.blocked == 0, "a move was refused before any write failed");
    step(world);
    check(world.blocked == 1, "a move that waited on a failing write was not reported");
    world.apply(world.notes.move(path, "one"));
    world.apply(world.notes.remove(path));
    check(world.blocked == 3 && world.work.empty(), "a move or delete of a failing note was not refused at once");
    world.broken = false;
    world.drain();
    check(world.files(true) == std::vector<fs::path>{path}, "a refused action happened later");
    world.checkFiles("after the refusals");
  }

  void stuckClose(const fs::path& base) {
    const fs::path folder = base / "stuck";
    fs::create_directories(folder);
    World world(folder, 0);
    openOne(world);

    world.broken = true;
    world.type();
    world.apply(world.notes.close());
    step(world);
    check(!world.notes.stuck(), "one failed write already asks the user");
    world.fire();
    step(world);
    check(world.notes.stuck() == Failure::Io, "the failed retry did not ask the user");
    world.notes.keepOpen();
    check(!world.notes.stuck(), "a note kept open still asks");
    world.apply(world.notes.close());
    step(world);
    check(world.notes.stuck().has_value(), "a second close of a failing note did not ask");
    world.broken = false;
    world.fire();
    step(world);
    check(!world.notes.stuck(), "a retry that succeeded still asks");
    world.drain();
    check(world.notes.idle(), "a retry that succeeded did not end the close");
    world.checkFiles("after the retry");

    // Too large to write, and too large to put beside.
    world.work.emplace_back(Open{world.files(false).front()});
    step(world);
    world.page = std::string(std::size_t{5} * 1024 * 1024, 'a');
    world.edit();
    world.apply(world.notes.close());
    for (int turn = 0; turn < 8; ++turn) {
      step(world);
      world.fire();
    }
    check(world.notes.stuck() == Failure::Refused, "a text too large to write did not say so");
    const std::vector<notes::Unsaved> texts = world.notes.unsaved();
    check(texts.size() == 1 && texts.front().text.ends_with(world.page), "the unsaved text is not whole");
    for (const notes::Unsaved& text : texts) {
      world.notes.drop(text.id, text.revision);
    }
    check(world.notes.idle() && world.notes.unsaved().empty(), "a text given up still holds the window");
  }

  // A rename event read late: the old name holds a new note by then, open on the page. It has no id, as a file
  // from another program may not, so only the check of the old name keeps the two apart.
  void lateRename(const fs::path& base) {
    const fs::path folder = base / "late-rename";
    fs::create_directories(folder);
    World world(folder, 0);
    world.failures = false;
    check(world.store.create("", "# note1\n").has_value(), "create");
    const fs::path from = world.files(false).front();
    fs::rename(folder / from, folder / "moved.md");
    std::ofstream(folder / from, std::ios::binary) << "# note2\n";
    world.events.push_back({.path = from, .to = "moved.md"});
    world.work.emplace_back(Open{from});
    step(world);
    world.event();
    step(world);
    world.type();
    world.apply(world.notes.close());
    world.drain();
    world.checkFiles("after a late rename");
  }

  // The read of a name arrives after the note has left it for a name another note now holds.
  void readOfAnOldName(const fs::path& base) {
    const fs::path folder = base / "old-name";
    fs::create_directories(folder);
    World world(folder, 0);
    const fs::path path = openOne(world);
    fs::rename(folder / path, folder / "moved.md");
    std::ofstream(folder / path, std::ios::binary) << "# note2\n";
    world.apply(world.notes.changed(path));
    world.apply(world.notes.renamed(path, "moved.md"));
    world.drain();
    check(world.page.find("note2") == std::string::npos, "the page took another note's text");
    world.type();
    world.apply(world.notes.close());
    world.drain();
    world.checkFiles("after the old name was read");
  }

  void scenario(unsigned seed, const fs::path& base) {
    g_seed = seed;
    const fs::path folder = base / std::to_string(seed);
    fs::create_directories(folder);
    World world(folder, seed);
    for (int i = 1; i <= 3; ++i) {
      const std::string text = "# note" + std::to_string(i) + "\n";
      check(world.store.create(i == 3 ? "one" : "", text).has_value(), "create");
    }
    for (int i = 0; i < 600; ++i) {
      world.step();
    }
    check(world.drain(), "the queues never ran dry");
    check(world.notes.idle(), "a note never came to rest");
    check(world.notes.held() <= 1, "a left note is still held");
    world.checkFiles("at rest");

    // Close while writes fail: it may only finish once every line is in a file.
    world.failures = true;
    world.pick();
    for (int i = 0; i < 40; ++i) {
      world.type();
      world.run();
      world.deliver();
    }
    world.apply(world.notes.close());
    for (int turn = 0; turn < 3000 && !world.notes.idle(); ++turn) {
      world.failures = turn < 200;
      world.run();
      world.deliver();
      world.event();
      world.fire();
    }
    check(world.notes.idle(), "close never finished");
    world.checkFiles("after close");

    // The process ends with a write in flight and newer lines in the page: the queue is run to its end, no timer.
    world.failures = false;
    world.drain();
    world.pick();
    world.drain();
    world.type();
    world.apply(world.notes.flush());
    world.type();
    world.apply(world.notes.close());
    while (!world.work.empty() || !world.replies.empty()) {
      world.run();
      world.deliver();
    }
    check(world.notes.idle(), "the end of the process left unsaved text");
    world.checkFiles("at the end of the process");
    fs::remove_all(folder);
  }

} // namespace

int main() {
  char pattern[] = "/tmp/notes-model-XXXXXX";
  const char* made = mkdtemp(pattern);
  if (made == nullptr) {
    return 1;
  }
  closeWhileReading(made);
  editability(made);
  emptyNotes(made);
  blockedActions(made);
  stuckClose(made);
  lateRename(made);
  readOfAnOldName(made);
  for (unsigned seed = 1; seed <= 400 && g_failures < 20; ++seed) {
    scenario(seed, made);
  }
  fs::remove_all(made);
  if (g_failures != 0) {
    std::fprintf(stderr, "%d failures\n", g_failures);
    return 1;
  }
  std::puts("open_note_test: ok");
  return 0;
}
