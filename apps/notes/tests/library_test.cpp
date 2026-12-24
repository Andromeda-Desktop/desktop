// The library over a real folder: file events are read after the files have moved on.
#include "library.h"
#include "open_note.h"
#include "unsaved.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace fs = std::filesystem;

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

    void type(const std::string& line) {
      page += line + "\n";
      apply(notes.edited());
      apply(notes.flush());
      pump();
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

} // namespace

int main() {
  char pattern[] = "/tmp/notes-library-XXXXXX";
  const char* made = mkdtemp(pattern);
  if (made == nullptr) {
    return 1;
  }
  renames(made);
  moves(made);
  unsaved(made);
  copies(made);
  fs::remove_all(made);
  if (g_failures != 0) {
    std::fprintf(stderr, "%d failures\n", g_failures);
    return 1;
  }
  std::puts("library_test: ok");
  return 0;
}
