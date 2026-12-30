// What is saved for the next restore: every open window, and the ones the user never closed.
#include "session_layout.h"
#include "tests/test_main.h"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

using namespace term;

namespace {

int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

using Open = std::vector<std::pair<SavedWindows::Window, SavedWindow>>;
using Saved = std::vector<SavedWindow>;

SavedWindow at(const std::string& cwd) { return {.sessions = {{.cwd = cwd, .name = ""}}}; }

const int kA = 0, kB = 0;

// The shells of every window are killed, one window after the other: all of them are still there to restore.
void killedWindowsStay() {
  SavedWindows saved;
  CHECK((saved.save(Open{{&kA, at("/a")}, {&kB, at("/b")}}) == Saved{at("/a"), at("/b")}));
  saved.killed(&kA);
  CHECK((saved.save(Open{{&kB, at("/b")}}) == Saved{at("/b"), at("/a")}));
  saved.killed(&kB);
  CHECK((saved.save(Open{}) == Saved{at("/a"), at("/b")}));
}

// A window the user closes is gone, also when it lost a shell before that.
void closedWindowsGo() {
  SavedWindows saved;
  (void)saved.save(Open{{&kA, at("/a")}, {&kB, at("/b")}});
  CHECK((saved.save(Open{{&kB, at("/b")}}) == Saved{at("/b")}));
  saved.killed(&kA); // not open any more
  CHECK((saved.save(Open{{&kB, SavedWindow{}}}).empty()));
  saved.killed(&kB); // nothing left in it to restore
  CHECK(saved.save(Open{}).empty());
}

// A first window in a folder stands beside what was saved, whatever happens to it.
void savedWindowsWaitForARestore() {
  SavedWindows saved;
  saved.wait({at("/yesterday"), at("/work")});
  CHECK((saved.save(Open{{&kA, at("/here")}}) == Saved{at("/here"), at("/yesterday"), at("/work")}));
  CHECK((saved.save(Open{}) == Saved{at("/yesterday"), at("/work")}));
}

// Each restored window is saved once at every step.
void restoreTakesEachWindowOnce() {
  SavedWindows saved;
  saved.wait({at("/yesterday"), at("/work")});
  CHECK(saved.next() == at("/yesterday"));
  CHECK((saved.save(Open{{&kA, at("/yesterday")}}) == Saved{at("/yesterday"), at("/work")}));
  CHECK(saved.next() == at("/work"));
  CHECK(!saved.next());
  CHECK((saved.save(Open{{&kA, at("/yesterday")}, {&kB, at("/work")}}) == Saved{at("/yesterday"), at("/work")}));
}

} // namespace

TEST_MAIN(saved_windows) {
  killedWindowsStay();
  closedWindowsGo();
  savedWindowsWaitForARestore();
  restoreTakesEachWindowOnce();
  if (failures > 0) return 1;
  std::puts("saved windows: ok");
  return 0;
}
