// Signal::emit with subscribers that disconnect each other, or destroy the signal, while it runs.

#include "core/signal.h"
#include "tests/test_main.h"

#include <memory>
#include <print>

namespace {
  int gFailures = 0;

  void expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "signal_test: {}", message);
      ++gFailures;
    }
  }
} // namespace

TEST_MAIN(signal) {
  {
    Signal<> signal;
    int second = 0;
    int third = 0;
    Signal<>::ScopedConnection other;
    const auto first = signal.connect([&] { other.disconnect(); });
    other = signal.connect([&] { ++second; });
    const auto last = signal.connect([&] { ++third; });
    signal.emit();
    expect(second == 0, "a subscriber disconnected by an earlier one was still called");
    expect(third == 1, "a subscriber after a disconnected one was not called");
    signal.emit();
    expect(third == 2, "the next emit lost a subscriber");
  }
  {
    Signal<int> signal;
    int calls = 0;
    Signal<int>::ScopedConnection self;
    self = signal.connect([&](int) {
      ++calls;
      self.disconnect();
    });
    signal.emit(1);
    signal.emit(2);
    expect(calls == 1, "a subscriber that disconnects itself must run once");
  }
  {
    auto signal = std::make_unique<Signal<>>();
    int after = 0;
    const auto first = signal->connect([&] { signal.reset(); });
    const auto second = signal->connect([&] { ++after; });
    signal->emit();
    expect(signal == nullptr && after == 1, "a signal destroyed by its subscriber did not finish the emit");
  }
  return gFailures == 0 ? 0 : 1;
}
