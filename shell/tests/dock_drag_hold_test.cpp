#include "shell/drag_hold.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>
#include <thread>

using namespace std::chrono_literals;

namespace {
  void pass(std::chrono::milliseconds time) {
    std::this_thread::sleep_for(time);
    TimerManager::instance().tick();
  }
}

TEST_MAIN(dock_drag_hold) {
  shell::DragHold hold;
  std::string opened;
  const auto over = [&](const char* place) { hold.over(place, 40ms, [&opened, place] { opened += place; }); };

  // Passing over an app opens nothing.
  over("a");
  pass(10ms);
  over("b");
  pass(10ms);
  over("");
  pass(60ms);
  TEST_CHECK(opened.empty());

  // Moving within one does not start the wait over, and it opens once.
  over("a");
  pass(25ms);
  over("a");
  pass(25ms);
  TEST_CHECK(opened == "a");
  over("a");
  pass(60ms);
  TEST_CHECK(opened == "a");

  // Back on it after leaving, it opens again; a drop ends the wait.
  over("b");
  over("a");
  pass(60ms);
  TEST_CHECK(opened == "aa");
  over("b");
  hold.end();
  pass(60ms);
  TEST_CHECK(opened == "aa");
  return 0;
}
