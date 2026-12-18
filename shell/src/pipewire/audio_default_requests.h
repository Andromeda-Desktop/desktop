#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

// One pending configured-default request per direction. Effective selection is a separate
// PipeWire observation; acceptance by the mixer does not change it.
class AudioDefaultRequests {
public:
  using Clock = std::chrono::steady_clock;
  struct Request {
    std::uint32_t id;
    std::uint64_t serial;
    std::string name;
    std::string mediaClass;
    Clock::time_point expires;
    bool automatic = false;
    std::function<bool()> stillValid;

    [[nodiscard]] bool matches(std::string_view actualClass, std::string_view actualName,
                               std::string_view actualSerial) const {
      return mediaClass == actualClass && name == actualName && std::to_string(serial) == actualSerial;
    }
  };

  void cancel(std::string_view mediaClass) { m_pending[index(mediaClass)].reset(); }

  void submit(Request request, Clock::time_point now) {
    auto& pending = m_pending[index(request.mediaClass)];
    if (request.automatic && pending && !pending->automatic && now < pending->expires) {
      return;
    }
    pending = std::move(request);
  }

  [[nodiscard]] Clock::time_point drain(Clock::time_point now, auto&& tryWrite, auto&& timedOut) {
    auto next = Clock::time_point::max();
    for (auto& pending : m_pending) {
      if (!pending) continue;
      if (now >= pending->expires) {
        timedOut(*pending);
        pending.reset();
      } else if ((pending->stillValid && !pending->stillValid()) || tryWrite(*pending)) {
        pending.reset();
      } else {
        next = std::min(next, pending->expires);
      }
    }
    return next;
  }

private:
  static std::size_t index(std::string_view mediaClass) { return mediaClass == "Audio/Source" ? 1 : 0; }
  std::array<std::optional<Request>, 2> m_pending;
};
