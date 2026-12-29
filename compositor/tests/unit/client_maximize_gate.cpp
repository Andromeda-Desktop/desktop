#include "view/client_maximize_gate.h"

#include "check.h"

#include <wayland-server-core.h>

using andromeda::ClientMaximizeGate;

namespace {
  void count(void* data) { ++*static_cast<int*>(data); }
  bool answered(uint32_t) { return true; }
  bool waiting(uint32_t) { return false; }
} // namespace

ANDROMEDA_TEST(anHonoredRestoreOpensTheGateAtMap) {
  ClientMaximizeGate gate;
  gate.holdRestore();
  CHECK(gate.begin(true, true, nullptr, count, nullptr));
  CHECK(gate.open() && !gate.restoreHeld());
}

ANDROMEDA_TEST(theGateWaitsForTheDispatchAndThenForTheAnswer) {
  wl_event_loop* loop = wl_event_loop_create();
  int runs = 0;
  {
    ClientMaximizeGate gate;
    CHECK(gate.begin(false, true, loop, count, &runs));
    gate.committed(answered);
    CHECK(!gate.open() && gate.restoreHeld());
    wl_event_loop_dispatch_idle(loop);
    CHECK(runs == 1);
    gate.dispatched(7);
    gate.committed(waiting);
    CHECK(!gate.open() && gate.restoreHeld());
    gate.committed([](uint32_t serial) { return serial == 7; });
    CHECK(gate.open() && !gate.restoreHeld());
  }
  wl_event_loop_destroy(loop);
}

ANDROMEDA_TEST(aRestoreAskedForBeforeTheMapStaysHeld) {
  wl_event_loop* loop = wl_event_loop_create();
  int runs = 0;
  {
    ClientMaximizeGate gate;
    gate.holdRestore();
    CHECK(gate.begin(false, false, loop, count, &runs));
    CHECK(gate.restoreHeld());
    gate.reset();
    CHECK(!gate.restoreHeld() && !gate.open());
  }
  wl_event_loop_dispatch_idle(loop);
  CHECK(runs == 0);
  wl_event_loop_destroy(loop);
}

int main() { return RUN_TESTS(); }
