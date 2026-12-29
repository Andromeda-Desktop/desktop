#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <source_location>
#include <string_view>
#include <vector>

/// Schedule a callback to run at the top of the next main loop iteration.
/// Safe to call from animation callbacks, event handlers, or anywhere else
/// where destroying the caller would be unsafe.
class DeferredCall {
public:
  // `where` is the owner in uses().
  static void callLater(std::function<void()> fn, std::source_location where = std::source_location::current());
  // Runs `fn` on the main loop only while `alive` (the owner's token) still lives.
  static void callLaterIfAlive(
      std::weak_ptr<const void> alive, std::function<void()> fn,
      std::source_location where = std::source_location::current()
  ) {
    callLater(
        [alive = std::move(alive), fn = std::move(fn)] {
          if (!alive.expired()) {
            fn();
          }
        },
        where
    );
  }
  // The calls each source file asked for since the start.
  struct Use {
    std::string_view file;
    std::uint64_t calls = 0;
  };
  [[nodiscard]] static std::vector<Use> uses();
  static std::vector<std::function<void()>> takePending();
  static void drainWakeFd();
  [[nodiscard]] static int wakeFd();

private:
  friend class MainLoop;
  static std::vector<std::function<void()>>& queue();
};
