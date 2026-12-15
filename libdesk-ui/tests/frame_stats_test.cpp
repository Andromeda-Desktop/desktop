#include "wayland/frame_stats.h"

#include "core/log.h"
#include "presentation-time-client-protocol.h"

#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>

namespace {
  std::string last;

  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s; last message: %s\n", what, last.c_str());
      std::exit(1);
    }
  }

  void expect(const char* text) { check(last.contains(text), text); }
} // namespace

int main() {
  setenv("DESK_FRAME_STATS", "trace", 1);
  setLogSink([](LogLevel, const char*, std::string_view message) {
    last = message;
    std::puts(last.c_str());
  });
  int fd[2];
  check(socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0, "socketpair");
  auto* display = wl_display_connect_to_fd(fd[0]);
  check(display != nullptr, "client connection");
  auto proxy = [&](const wl_interface* type) {
    return wl_proxy_create(reinterpret_cast<wl_proxy*>(display), type);
  };
  auto* presentation = proxy(&wp_presentation_interface);
  auto* surface = proxy(&wl_surface_interface);
  auto* a = proxy(&wl_output_interface);
  auto* b = proxy(&wl_output_interface);
  auto lookup = [&](wl_output* output) {
    return output == reinterpret_cast<wl_output*>(a) ? OutputId{11} : OutputId{23};
  };

  // Read feedback requests and send the corresponding protocol events over the other end of the socket.
  auto submit = [&](FrameStats& stats, bool animated, bool drop = false) {
    stats.beginFrame(animated);
    if (drop) stats.dropFrame();
    stats.addCpu(1.25F);
    stats.endFrame();
    std::uint32_t request[4];
    check(wl_display_flush(display) == sizeof(request), "feedback request size");
    check(recv(fd[1], request, sizeof(request), MSG_WAITALL) == sizeof(request), "feedback request");
    check(request[0] == wl_proxy_get_id(presentation) && request[2] == wl_proxy_get_id(surface), "feedback target");
    return request[3];
  };
  auto emit = [&](std::initializer_list<std::uint32_t> words) {
    const auto bytes = words.size() * sizeof(std::uint32_t);
    check(send(fd[1], words.begin(), bytes, 0) == static_cast<ssize_t>(bytes), "event write");
    check(wl_display_dispatch(display) >= 1, "event dispatch");
  };
  auto sync = [&](unsigned id, wl_proxy* output) { emit({id, 12U << 16, wl_proxy_get_id(output)}); };
  auto presented = [&](unsigned id, unsigned ns, unsigned seq, unsigned high = 0) {
    emit({id, (36U << 16) | 1U, 0, 9, ns, 100, high, seq, 7});
  };
  auto discard = [&](unsigned id) { emit({id, (8U << 16) | 2U}); };
  {
    FrameStats stats(reinterpret_cast<wp_presentation*>(presentation), reinterpret_cast<wl_surface*>(surface),
                     "Files", lookup);
    auto one = submit(stats, true);
    auto two = submit(stats, true);
    auto three = submit(stats, false);
    expect("swap_attempt Files#1");
    sync(one, a);
    sync(two, b);
    sync(three, b);
    presented(one, 100, 1);
    expect("requested_for_attempt 1 output 11");
    presented(two, 950, 1, 1);
    expect("requested_for_attempt 2 output 23 time_ns 9000000950 refresh_ns 100 sequence 4294967297 flags 7");
    presented(three, 1050, 4, 1);
    expect("anim Files#1 frames 3 p99_cpu_ms 1.25 missed n/a");
    expect("output mixed missing_output 0 sequence_pairs 1 sequence_gaps 2");
    expect("unknown_pairs 1 untimed_pairs 0 known_missed 2 swap_match unverified");

    one = submit(stats, true);
    two = submit(stats, false);
    sync(one, a);
    presented(one, 100, 0);
    presented(two, 1100, 0);
    expect("missed n/a");
    expect("missing_output 1");

    one = submit(stats, true);
    stats.stateCommit();
    discard(one);
    two = submit(stats, false);
    discard(two);
    expect("missed 1 discarded 1 swap_attempts 2 unavailable 0 state_discards 1");

    one = submit(stats, true);
    sync(one, b);
    presented(one, 100, 1);
    submit(stats, true, true);
    two = submit(stats, false);
    sync(two, b);
    presented(two, 700, 7);
    expect("missed n/a");
    expect("swap_attempts 2");
    submit(stats, true);
  }
  expect("incomplete Files#5 swap_attempts 1 pending 1 missed n/a");
  {
    FrameStats stats(nullptr, reinterpret_cast<wl_surface*>(surface), "Unavailable", lookup);
    stats.beginFrame(true);
    stats.endFrame();
    stats.beginFrame(false);
    stats.endFrame();
    expect("missed n/a discarded 0 swap_attempts 2 unavailable 2");
  }
  for (auto* p : {a, b, surface, presentation}) wl_proxy_destroy(p);
  wl_display_disconnect(display);
  close(fd[1]);
  setLogSink(nullptr);
}
