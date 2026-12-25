#pragma once

#include "core/timer_manager.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

class SystemBus;
namespace sdbus {
  class IProxy;
}

// Switch user: whether somebody else is at the screen, from System1's People.AtScreen (a uid, 0 for a login screen).
// Without the service nobody is away.
class AwayWatch {
public:
  using Callback = std::function<void(bool away)>;

  AwayWatch(SystemBus& bus, Callback callback);
  ~AwayWatch();

  AwayWatch(const AwayWatch&) = delete;
  AwayWatch& operator=(const AwayWatch&) = delete;

  [[nodiscard]] bool away() const noexcept { return m_away.value_or(false); }

private:
  void apply(std::uint32_t atScreen);
  void set(bool away);

  std::unique_ptr<sdbus::IProxy> m_people;
  Callback m_callback;
  std::optional<bool> m_away;
  Timer m_firstAway;
};
