// Random presses, late and out-of-order replies, refusals, outside changes and timeouts against Requested: while a
// request is open it shows the newest wish, and it always ends at the real value.
#include "core/requested.h"

#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

namespace {
  void check(bool ok, const char* what, unsigned seed) {
    if (!ok) {
      std::fprintf(stderr, "requested: %s (seed %u)\n", what, seed);
      std::exit(1);
    }
  }
} // namespace

int main() {
  struct Call {
    Requested<int>::Ticket ticket;
    int value;
  };
  for (unsigned seed = 0; seed < 4000; ++seed) {
    std::mt19937 random(seed);
    const auto pick = [&random](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    int actual = 0;
    std::optional<int> newest; // the wish a control must show
    Requested<int>::Ticket newestTicket;
    bool newestAccepted = false;
    int gaveUp = 0;
    Requested<int> requested([&gaveUp] { ++gaveUp; }, std::chrono::milliseconds(0));
    std::vector<Call> calls;

    const auto closeIfReached = [&] {
      if (newest && newestAccepted && *newest == actual) {
        newest.reset();
      }
    };
    for (int step = 0; step < 60; ++step) {
      switch (pick(6)) {
      case 0: {
        const int wish = pick(3);
        newestTicket = requested.request(wish);
        newest = wish;
        newestAccepted = false;
        calls.push_back({newestTicket, wish});
        break;
      }
      case 1: // a reply, of any call still out
      case 2: {
        if (calls.empty()) {
          break;
        }
        const auto at = calls.begin() + pick(static_cast<int>(calls.size()));
        const Call call = *at;
        calls.erase(at);
        const bool current = newest && call.ticket == newestTicket;
        if (pick(4) == 0) {
          check(requested.end(call.ticket) == current, "a refusal ends exactly the newest request", seed);
          if (current) {
            newest.reset();
          }
          break;
        }
        if (pick(2) == 0) { // the change arrives before the reply
          actual = call.value;
          requested.observe(actual);
          closeIfReached();
        }
        requested.accepted(call.ticket, actual);
        if (newest && call.ticket == newestTicket) {
          newestAccepted = true;
          closeIfReached();
        }
        break;
      }
      case 3: // the real value follows, or something else changes it
        actual = newest && pick(2) == 0 ? *newest : pick(3);
        requested.observe(actual);
        closeIfReached();
        break;
      case 4: {
        const bool answered = newest.has_value() && newestAccepted;
        const int before = gaveUp;
        TimerManager::instance().tick();
        check(gaveUp == before + (answered ? 1 : 0), "only an answered request times out, and once", seed);
        if (answered) {
          newest.reset();
        }
        break;
      }
      default:
        break;
      }
      check(requested.open() == newest.has_value(), "open exactly while a wish waits", seed);
      check(requested.value(actual) == newest.value_or(actual), "shows the newest wish, else the real value", seed);
    }
    if (newest) { // the last reply comes
      requested.accepted(newestTicket);
    }
    TimerManager::instance().tick();
    check(!requested.open() && requested.value(actual) == actual, "ends at the real value", seed);
  }
  return 0;
}
