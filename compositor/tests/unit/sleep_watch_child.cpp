// SleepWatch on the system bus that DBUS_SYSTEM_BUS_ADDRESS names, driven by tests/sleep_watch_bus.py: prints
// "sleeping 0|1", "late", "darken", "settled", "stalled" and "resumed" for its callbacks, and takes stdin lines: "ready"
// calls ready(), "lit" keeps the outputs powered, "off" powers them off, calls outputSettled() and prints "told".
#include "server/sleep_watch.h"

#include <cstdio>
#include <cstring>
#include <unistd.h>
#include <wayland-server-core.h>

namespace {
  bool running = true;
  bool dark = true;

  int onStdin(int fd, uint32_t /*mask*/, void* data) {
    char buffer[64];
    const ssize_t n = read(fd, buffer, sizeof(buffer));
    if (n <= 0) {
      running = false;
      return 0;
    }
    auto* watch = static_cast<andromeda::SleepWatch*>(data);
    const auto told = [&](const char* word) {
      return memmem(buffer, static_cast<size_t>(n), word, std::strlen(word)) != nullptr;
    };
    if (told("lit")) {
      dark = false;
    }
    if (told("ready")) {
      watch->ready();
    }
    if (told("off")) {
      dark = true;
      watch->outputSettled();
      std::printf("told\n");
    }
    return 0;
  }
} // namespace

int main() {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  wl_event_loop* loop = wl_event_loop_create();
  {
    andromeda::SleepWatch watch(
        loop, [](bool sleeping) { std::printf("sleeping %d\n", sleeping ? 1 : 0); }, [] { std::printf("late\n"); },
        [] { std::printf("darken\n"); }, [] { return dark; }, [] { std::printf("settled\n"); },
        [] { std::printf("stalled\n"); }, [] { std::printf("resumed\n"); }
    );
    wl_event_loop_add_fd(loop, STDIN_FILENO, WL_EVENT_READABLE, onStdin, &watch);
    while (running) {
      wl_event_loop_dispatch(loop, -1);
    }
  }
  wl_event_loop_destroy(loop);
  return 0;
}
