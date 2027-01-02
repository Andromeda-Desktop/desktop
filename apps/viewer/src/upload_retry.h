#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <unordered_map>

namespace viewer {

  // When a picture that could not be put on the graphics card is tried again: further apart each time, and after the last
  // time only once there is another picture for it.
  class UploadRetry {
  public:
    using Key = std::uint64_t;
    using Time = std::chrono::steady_clock::time_point;
    static constexpr std::array kWaits{std::chrono::milliseconds{50}, std::chrono::milliseconds{200}, std::chrono::milliseconds{800},
                                       std::chrono::milliseconds{3200}};

    [[nodiscard]] bool due(Key key, Time now) const {
      const auto it = m_failed.find(key);
      return it == m_failed.end() || (it->second.next && *it->second.next <= now);
    }
    // False when it was the last time.
    bool failed(Key key, Time now) {
      Failed& failed = m_failed[key];
      failed.next = failed.times < kWaits.size() ? std::optional(now + kWaits[failed.times]) : std::nullopt;
      ++failed.times;
      return failed.next.has_value();
    }
    [[nodiscard]] bool gaveUp(Key key) const {
      const auto it = m_failed.find(key);
      return it != m_failed.end() && !it->second.next;
    }
    // After everything that was due had its turn: what was not tried is not there any more.
    void forgetDue(Time now) {
      std::erase_if(m_failed, [now](const auto& entry) { return entry.second.next && *entry.second.next <= now; });
    }
    void clear(Key key) { m_failed.erase(key); }
    void clear() { m_failed.clear(); }
    // How long until one of them is due; nothing when none is to come.
    [[nodiscard]] std::optional<std::chrono::milliseconds> wait(Time now) const {
      std::optional<std::chrono::milliseconds> least;
      for (const auto& [key, failed] : m_failed) {
        if (failed.next) {
          const auto in = std::max(std::chrono::milliseconds{1}, std::chrono::ceil<std::chrono::milliseconds>(*failed.next - now));
          least = least ? std::min(*least, in) : in;
        }
      }
      return least;
    }

  private:
    struct Failed {
      std::size_t times = 0;
      std::optional<Time> next;
    };
    std::unordered_map<Key, Failed> m_failed;
  };

} // namespace viewer
