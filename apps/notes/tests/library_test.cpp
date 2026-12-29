// The library over a real folder: file events are read after the files have moved on.
#include "library.h"
#include "open_note.h"
#include "unsaved.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace fs = std::filesystem;

namespace {
  // Takes the place of fsync(2) in this process: a test sees each path synced, and can refuse it.
  std::function<int(const fs::path&)> onSync;
} // namespace

extern "C" int fsync(int fd) {
  if (!onSync) {
    return 0;
  }
  std::error_code error;
  errno = onSync(fs::read_symlink("/proc/self/fd/" + std::to_string(fd), error));
  return errno == 0 ? 0 : -1;
}

namespace {

  int g_failures = 0;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what.c_str());
      ++g_failures;
    }
  }

  std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  void put(const fs::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; }

  // What the window does between the open notes and the library.
  struct Window {
    fs::path root;
    std::string page;
    notes::OpenNotes notes{[this](notes::View) { return page; }, root};
    std::shared_ptr<const notes::Catalogue> catalogue;
    std::set<notes::SessionId> timers; // the save timers the app would run
    notes::Library library;

    explicit Window(const fs::path& folder)
        : root(folder), library(folder, folder.string() + ".index", folder.string() + ".unsaved",
                                {.catalogue = [this](auto now) { catalogue = std::move(now); },
                                 .fileChanged = [this](const fs::path& note) { apply(notes.changed(note)); },
                                 .fileRenamed = [this](const fs::path& from, const fs::path& to) {
                                   apply(notes.renamed(from, to));
                                 }}) {}

    void apply(notes::Jobs jobs) {
      for (notes::Job& job : jobs) {
        if (auto* adopt = std::get_if<notes::AdoptJob>(&job)) {
          page = std::move(adopt->body);
        } else if (const auto* save = std::get_if<notes::SaveJob>(&job)) {
          library.save(save->path, save->base, save->next, [this, id = save->id](auto result) {
            apply(notes.saved(id, std::move(result)));
          });
        } else if (const auto* load = std::get_if<notes::ReadJob>(&job)) {
          library.read(load->path, [this, id = load->id](auto result) { apply(notes.read(id, std::move(result))); });
        } else if (const auto* timer = std::get_if<notes::TimerJob>(&job)) {
          timers.insert(timer->id);
        }
      }
    }

    // Reads the queued file events and lets every job they start finish.
    void pump() {
      for (int round = 0; round < 4; ++round) {
        library.watcher().processEvents();
        library.finish();
      }
    }

    // Whether the window can offer the note.
    [[nodiscard]] bool lists(const fs::path& note) const {
      return catalogue != nullptr
          && std::ranges::any_of(catalogue->rows, [&](const auto& row) { return row.path == note; });
    }

    void show(const fs::path& note) {
      apply(notes.show(note, slurp(root / note), true));
      page = notes.shownBody();
    }

    // Types a line and saves at once, as a window that loses focus does.
    void typeAndFlush(const std::string& line) {
      page += line + "\n";
      apply(notes.edited());
      apply(notes.flush());
      pump();
    }

    // The debounce ends.
    void elapse() {
      for (const notes::SessionId id : std::exchange(timers, {})) {
        apply(notes.timer(id));
      }
      pump();
    }

    // A note being read again at the flush is written only when the debounce ends.
    void type(const std::string& line) {
      typeAndFlush(line);
      elapse();
    }
  };

  std::vector<fs::path> listed(const fs::path& folder) {
    std::vector<fs::path> found;
    std::error_code error;
    for (const auto& entry : fs::recursive_directory_iterator(folder, error)) {
      if (entry.is_regular_file() && entry.path().filename().string().front() != '.') {
        found.push_back(entry.path().lexically_relative(folder));
      }
    }
    std::ranges::sort(found);
    return found;
  }

  std::size_t holding(const fs::path& folder, const std::string& line) {
    return static_cast<std::size_t>(std::ranges::count_if(listed(folder), [&](const fs::path& note) {
      return slurp(folder / note).find(line) != std::string::npos;
    }));
  }

  // Text the process could not write comes back at the next start, and is never lost on the way.
  void unsaved(const fs::path& base) {
    const fs::path folder = base / "unsaved-notes";
    const fs::path kept = base / "state" / "unsaved";
    check(notes::keepUnsaved(kept, "work/plan.md", "# plan\nfirst line\n"), "keep");
    check(notes::keepUnsaved(kept, ".deleted/old.md", "# old\nsecond line\n"), "keep");
    check(notes::keepUnsaved(kept, "huge.md", "# huge\n" + std::string(std::size_t{5} * 1024 * 1024, 'a')), "keep");
    check(listed(kept).size() == 3, "one file per note");
    check((fs::status(kept).permissions() & fs::perms::all) == fs::perms::owner_all, "the folder is not private");
    for (const fs::path& file : listed(kept)) {
      check((fs::status(kept / file).permissions() & fs::perms::all)
                == (fs::perms::owner_read | fs::perms::owner_write),
            "a kept text is not private");
    }
    {
      notes::Library library(folder, folder.string() + ".index", kept,
                             {.catalogue = [](const auto&) {},
                              .fileChanged = [](const fs::path&) {},
                              .fileRenamed = [](const fs::path&, const fs::path&) {}});
      library.finish();
    }
    check(holding(folder, "first line") == 1 && slurp(folder / "work" / "plan.md").find("first line") != std::string::npos,
          "a kept text did not come back into its notebook");
    check(slurp(folder / "old.md").find("second line") != std::string::npos, "a text of a deleted note did not come back");
    check(listed(kept).size() == 1, "only the text too large for a note stays");

    // The process dies between making the note and removing the kept file.
    check(notes::keepUnsaved(kept, "crash.md", "# crash\nthird line\n"), "keep");
    desk::notes::Store store(folder, [](const fs::path&, std::string_view) { return false; });
    struct Crash {};
    try {
      notes::restoreUnsaved(kept, store, [](const fs::path&) { throw Crash{}; });
      check(false, "the crash did not happen");
    } catch (const Crash&) {
    }
    check(listed(kept).size() == 2 && holding(folder, "third line") == 1, "the crash lost a text");
    notes::restoreUnsaved(kept, store);
    check(listed(kept).size() == 1 && holding(folder, "third line") == 2, "the text did not survive the crash");
  }

  // A copy saved elsewhere still names the note's pictures and links.
  void copies(const fs::path& base) {
    const fs::path folder = base / "copy notes";
    const fs::path outside = base / "out" / "deep";
    fs::create_directories(folder / "Work");
    fs::create_directories(folder / ".attachments");
    fs::create_directories(outside);
    put(folder / ".attachments" / "p.png", "picture");
    notes::Library library(folder, folder.string() + ".index", folder.string() + ".unsaved",
                           {.catalogue = [](const auto&) {},
                            .fileChanged = [](const fs::path&) {},
                            .fileRenamed = [](const fs::path&, const fs::path&) {}});
    const std::string text = "# plan\n![](../.attachments/p.png)\n[hall](Hall.md) [site](https://example.org/a)\n"
                             "```\n![](../.attachments/p.png)\n```\n";
    const auto save = [&](const fs::path& file) {
      bool written = false;
      library.writeCopy(file, "Work", text, [&](auto result) { written = result.has_value(); });
      library.finish();
      check(written, "the copy was not written");
      return slurp(file);
    };

    check(save(outside / "plan.md")
              == "# plan\n![](../../copy%20notes/.attachments/p.png)\n"
                 "[hall](../../copy%20notes/Work/Hall.md) [site](https://example.org/a)\n"
                 "```\n![](../.attachments/p.png)\n```\n",
          "a copy outside the notes does not name the same files");
    check(fs::exists(outside / "../../copy notes/.attachments/p.png"), "the rewritten target names no file");
    check(save(folder / "Work" / "plan 2.md") == text, "a copy beside the note was rewritten");
    check(save(folder / "plan.md").find("![](.attachments/p.png)") != std::string::npos,
          "a copy at the top of the notes lost the picture");
  }

  // Kept texts and copies are the only ones left of their note: on the disk before anything reports them written.
  void onDisk(const fs::path& base) {
    const fs::path kept = base / "synced" / "unsaved";
    const fs::path outside = base / "synced" / "out";
    const fs::path copy = outside / "plan.md";
    fs::create_directories(outside);
    using Steps = std::vector<std::string>;
    Steps steps;
    const auto record = [&](const fs::path& folder) {
      return [&steps, folder](const fs::path& path) {
        const bool named = std::ranges::any_of(fs::directory_iterator(folder), [](const fs::directory_entry& entry) {
          return entry.path().extension() != ".tmp";
        });
        steps.push_back(path == folder ? (named ? "name" : "no name") : named ? "late bytes" : "bytes");
        return 0;
      };
    };
    const auto writeCopy = [&](const std::string& text) {
      notes::Library library(base / "synced" / "notes", base / "synced.index", {},
                             {.catalogue = [](const auto&) {},
                              .fileChanged = [](const fs::path&) {},
                              .fileRenamed = [](const fs::path&, const fs::path&) {}});
      bool written = false;
      library.writeCopy(copy, "", text, [&](auto result) { written = result.has_value(); });
      library.finish();
      return written;
    };
    const Steps whole{"bytes", "name"};

    onSync = record(kept);
    check(notes::keepUnsaved(kept, "plan.md", "typed") && steps == whole, "a kept text is not on the disk");
    onSync = [](const fs::path&) { return EIO; };
    check(!notes::keepUnsaved(kept, "plan.md", "later") && listed(kept).size() == 1,
          "a text the disk did not take counts as kept");

    steps.clear();
    onSync = record(outside);
    check(writeCopy("typed") && steps == whole, "a copy is not on the disk");
    onSync = [](const fs::path&) { return EIO; };
    check(!writeCopy("later") && slurp(copy) == "typed", "a copy the disk did not take replaced the file");
    onSync = nullptr;
  }

  void renames(const fs::path& base) {
    const fs::path folder = base / "renames";
    fs::create_directories(folder);
    put(folder / "a.md", "# note1\n");
    put(folder / "c.md", "# note3\n");
    Window window(folder);
    window.pump();

    // The old name holds another note before the rename is read: that note stays where it is.
    fs::rename(folder / "a.md", folder / "b.md");
    put(folder / "a.md", "# note2\n");
    window.show("a.md");
    window.pump();
    window.type("typed in note2");
    check(window.notes.shownPath() != nullptr && *window.notes.shownPath() == "a.md",
          "a late rename event took the new note to the old note's name");
    check(slurp(folder / "a.md").find("typed in note2") != std::string::npos, "the typed line is not in its note");
    check(slurp(folder / "b.md").find("typed in note2") == std::string::npos,
          "text typed in one note reached another note's file");

    // A real rename is followed, and the note never shows as gone.
    window.show("c.md");
    window.pump();
    fs::rename(folder / "c.md", folder / "d.md");
    window.pump();
    check(!window.notes.shownGone(), "a renamed note shows as gone");
    check(window.notes.shownPath() != nullptr && *window.notes.shownPath() == "d.md", "the rename was not followed");
    window.type("typed after the rename");
    check(slurp(folder / "d.md").find("typed after the rename") != std::string::npos, "the line missed the renamed note");
    check(!fs::exists(folder / "c.md"), "the old name came back");
  }

  // Pumps until `done`, for what a rescan thread or a late half of a move brings.
  bool pumpUntil(Window& window, const std::function<bool()>& done) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done()) {
      if (std::chrono::steady_clock::now() > until) {
        return false;
      }
      window.pump();
      std::this_thread::yield();
    }
    return true;
  }

  // A file event just before the typing has the note being read again: the words reach the file when the debounce
  // ends, whether that is before or after the read returns.
  void rereading(const fs::path& base) {
    const fs::path folder = base / "rereading";
    fs::create_directories(folder);
    put(folder / "a.md", "# note1\n");
    Window window(folder);
    window.show("a.md");
    window.pump();
    const auto holds = [&](const std::string& line) { return slurp(folder / "a.md").find(line) != std::string::npos; };

    window.apply(window.notes.changed("a.md"));
    window.typeAndFlush("typed while it was read");
    check(!holds("typed while it was read"), "the flush wrote during a re-read: the wait is no longer covered");
    window.elapse();
    check(holds("typed while it was read"), "words typed during a re-read never reached the note");

    window.apply(window.notes.changed("a.md"));
    window.page += "typed as the debounce ended\n";
    window.apply(window.notes.edited());
    window.elapse();
    check(holds("typed as the debounce ended"), "words whose debounce ended during a re-read were lost");
  }

  // Another program (Files, a sync) moves the shown note: it is followed, and only a removal shows as gone.
  void moves(const fs::path& base) {
    const fs::path folder = base / "moves";
    fs::create_directories(folder / "work");
    put(folder / "a.md", "---\nid: one\n---\n# note1\n");
    put(folder / "plain.md", "# note2\n");
    Window window(folder);
    check(pumpUntil(window, [&] { return window.lists("a.md") && window.lists("plain.md"); }), "the notes are not listed");
    const auto at = [&](const fs::path& note) {
      return window.notes.shownPath() != nullptr && *window.notes.shownPath() == note && !window.notes.shownGone()
          && window.lists(note);
    };
    const auto follows = [&](const fs::path& from, const fs::path& to, const std::string& what) {
      fs::create_directories((folder / to).parent_path());
      fs::rename(folder / from, folder / to);
      check(pumpUntil(window, [&] { return at(to); }), what + " was not followed");
      window.type("typed after " + what);
      check(slurp(folder / to).find("typed after " + what) != std::string::npos, what + ": the line missed the note");
      check(!fs::exists(folder / from), what + ": the old place came back");
    };

    window.show("a.md");
    window.pump();
    follows("a.md", "work/a.md", "a move to another notebook");
    follows("work/a.md", "fresh/a.md", "a move to a new notebook");
    fs::rename(folder / "fresh", folder / "renamed");
    check(pumpUntil(window, [&] { return at("renamed/a.md"); }), "a renamed notebook was not followed");

    window.show("plain.md");
    window.pump();
    follows("plain.md", "work/plain.md", "a move of a note without an id");

    fs::remove(folder / "work" / "plain.md");
    check(pumpUntil(window, [&] { return window.notes.shownGone(); }), "a removed note does not show as gone");
  }

  // Notes moved, rewritten and removed while Notes is not running, as the next start finds them again.
  void restored(const fs::path& base) {
    const fs::path folder = base / "restored";
    fs::create_directories(folder / "work");
    const auto note = [](const std::string& id) { return "---\nid: " + id + "\n---\n# " + id + "\n"; };
    for (const char* name : {"moved", "swapped", "rewritten", "removed", "replaced"}) {
      put(folder / (std::string(name) + ".md"), note(name));
    }
    put(folder / "plain.md", "# plain\n");

    const auto scanned = [](Window& window) {
      return pumpUntil(window, [&] { return window.catalogue != nullptr && !window.catalogue->scanning; });
    };
    std::vector<desk::notes::Row> remembered;
    {
      Window window(folder);
      check(scanned(window), "the notes were not read");
      remembered = window.catalogue->rows;
    }
    check(remembered.size() == 6, "not every note is listed");
    const auto was = [&](const fs::path& path) {
      const auto row = std::ranges::find(remembered, path, &desk::notes::Row::path);
      return row == remembered.end() ? desk::notes::Row{} : *row;
    };

    fs::rename(folder / "moved.md", folder / "work" / "moved.md");
    fs::rename(folder / "plain.md", folder / "work" / "plain.md");
    fs::rename(folder / "swapped.md", folder / "work" / "swapped.md");
    put(folder / "swapped.md", note("another"));
    put(folder / "work" / "new-file", note("rewritten") + "a line another program added\n");
    fs::rename(folder / "work" / "new-file", folder / "rewritten.md");
    fs::remove(folder / "removed.md");
    fs::remove(folder / "replaced.md");
    put(folder / "replaced.md", note("other"));

    Window window(folder);
    check(scanned(window), "the notes were not read again");
    const auto now = [&](const desk::notes::Row& row) {
      const desk::notes::Row* found = notes::foundAgain(row, *window.catalogue);
      return found == nullptr ? fs::path() : found->path;
    };
    check(now(was("moved.md")) == "work/moved.md", "a moved note was not found");
    check(now(was("plain.md")) == "work/plain.md", "a moved note without an id was not found");
    check(now(was("swapped.md")) == "work/swapped.md", "another note at the old name was taken for the moved one");
    check(now(was("rewritten.md")) == "rewritten.md", "a note written as a new file was not found at its path");
    check(now(was("removed.md")).empty(), "a removed note was found");
    check(now(was("replaced.md")).empty(), "another note at its name was taken for a removed one");
    desk::notes::Row renumbered = was("moved.md");
    renumbered.device += 1000;
    check(now(renumbered) == "work/moved.md", "a moved note was lost with a new device number");
  }

} // namespace

int main() {
  char pattern[] = "/tmp/notes-library-XXXXXX";
  const char* made = mkdtemp(pattern);
  if (made == nullptr) {
    return 1;
  }
  renames(made);
  rereading(made);
  moves(made);
  restored(made);
  unsaved(made);
  copies(made);
  onDisk(made);
  fs::remove_all(made);
  if (g_failures != 0) {
    std::fprintf(stderr, "%d failures\n", g_failures);
    return 1;
  }
  std::puts("library_test: ok");
  return 0;
}
