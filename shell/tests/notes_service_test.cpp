// NotesService over a real folder: changes made outside it arrive with the timed lines that appeared, and jobs run
// on its worker answer on the main thread.
#include "core/deferred_call.h"
#include "notes/notes_service.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <poll.h>
#include <print>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

  namespace fs = std::filesystem;
  using desk::notes::TimedLine;

  // Runs what reaches the main thread until `done`; five seconds without anything is a failure.
  void until(const std::function<bool()>& done, std::string_view what) {
    while (!done()) {
      pollfd fd{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0};
      if (::poll(&fd, 1, 5000) <= 0) {
        std::println(stderr, "nothing came: {}", what);
        std::exit(EXIT_FAILURE);
      }
      DeferredCall::drainWakeFd();
      for (const auto& fn : DeferredCall::takePending()) {
        fn();
      }
    }
  }

  void write(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
  }

} // namespace

TEST_MAIN(notes_service) {
  const fs::path root = fs::temp_directory_path() / ("notes-service-" + std::to_string(getpid()));
  fs::remove_all(root);
  write(root / "Old.md", "- [ ] Before @2026-06-10 09:00\n");

  NotesService notes(root);
  std::vector<TimedLine> appeared;
  int changes = 0;
  notes.addChangeCallback([&](const std::vector<TimedLine>& lines) {
    ++changes;
    appeared.insert(appeared.end(), lines.begin(), lines.end());
  });
  const auto appearedIn = [&](const fs::path& note) {
    return std::ranges::any_of(appeared, [&](const TimedLine& line) { return line.path == note; });
  };
  const auto titles = [&] {
    std::vector<std::string> out;
    bool answered = false;
    notes.rows([&](std::vector<desk::notes::Row> rows) {
      for (const auto& row : rows) {
        out.push_back(row.path.string());
      }
      answered = true;
    });
    until([&] { return answered; }, "rows");
    std::ranges::sort(out);
    return out;
  };

  notes.start();
  until([&] { return changes > 0; }, "the first scan");
  TEST_CHECK(appeared.empty());
  TEST_CHECK((titles() == std::vector<std::string>{"Old.md"}));

  write(root / "Plan.md", "- [ ] Call @2026-06-10 10:00\n- Key words #key\n");
  until([&] { return appearedIn("Plan.md"); }, "a new note");

  write(root / "Work" / "Launch.md", "- [ ] Ship @2026-06-11 10:00\n");
  until([&] { return appearedIn("Work/Launch.md"); }, "a note in a new folder");
  write(root / "Work" / "Second.md", "- [ ] Tell @2026-06-12 10:00\n");
  until([&] { return appearedIn("Work/Second.md"); }, "a second note in that folder");

  fs::rename(root / "Plan.md", root / "Plans.md");
  until([&] { return appearedIn("Plans.md"); }, "a renamed note");

  fs::rename(root / "Work", root / "Job");
  until([&] { return appearedIn("Job/Launch.md") && appearedIn("Job/Second.md"); }, "a renamed folder");

  fs::remove(root / "Old.md");
  until(
      [&] { return titles() == std::vector<std::string>{"Job/Launch.md", "Job/Second.md", "Plans.md"}; },
      "a removed note"
  );

  std::vector<desk::notes::ListedLine> points;
  notes.keyPoints("Plans.md", [&](std::vector<desk::notes::ListedLine> found) { points = std::move(found); });
  until([&] { return !points.empty(); }, "key points");
  TEST_CHECK(points.size() == 1 && points[0].text == "Key words");

  appeared.clear();
  bool edited = false;
  notes.ask<bool>(
      [](desk::notes::Index&, desk::notes::Store& store) {
        using namespace std::chrono;
        return store
            .edit("Plans.md", desk::notes::RetimeLine{{"- [ ] Call @2026-06-10 10:00", 0}, {2026y / 6 / 13, minutes(600)}})
            .has_value();
      },
      [&](bool ok) { edited = ok; }
  );
  until([&] { return edited && appearedIn("Plans.md"); }, "its own write");

  // A callback that is removed is not called again, also when it removes itself.
  int once = 0;
  std::uint64_t own = 0;
  own = notes.addChangeCallback([&](const std::vector<TimedLine>&) {
    ++once;
    notes.removeChangeCallback(own);
  });
  int after = 0;
  notes.addChangeCallback([&](const std::vector<TimedLine>&) { ++after; });
  write(root / "One.md", "One\n");
  until([&] { return after == 1; }, "a change");
  write(root / "Two.md", "Two\n");
  until([&] { return after == 2; }, "another change");
  TEST_CHECK(once == 1);
  fs::remove(root / "One.md");
  fs::remove(root / "Two.md");
  until(
      [&] { return titles() == std::vector<std::string>{"Job/Launch.md", "Job/Second.md", "Plans.md"}; }, "both gone"
  );

  notes.stop();
  const int before = changes;
  notes.run([](desk::notes::Index&, desk::notes::Store&) { std::abort(); });
  notes.start();
  until([&] { return changes > before; }, "the scan of a second start");

  notes.stop();
  fs::remove_all(root);
  return 0;
}
