#pragma once

#include "core/timer_manager.h"
#include "dbus/name_owner_watch.h"

#include <chrono>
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

  // A login starts the session while the login screen is still in front, for about a second: a first "somebody else"
  // counts after `firstWait`, for who acts on it at once.
  static constexpr std::chrono::milliseconds kLoginWait{10'000};

  AwayWatch(SystemBus& bus, Callback callback, std::chrono::milliseconds firstWait = kLoginWait);
  ~AwayWatch();

  AwayWatch(const AwayWatch&) = delete;
  AwayWatch& operator=(const AwayWatch&) = delete;

  [[nodiscard]] bool away() const noexcept { return m_away.value_or(false); }

private:
  void read();
  void apply(std::uint32_t atScreen);
  void set(bool away);

  std::unique_ptr<sdbus::IProxy> m_people;
  NameOwnerWatch m_owner;
  Callback m_callback;
  std::chrono::milliseconds m_firstWait;
  std::optional<bool> m_away;
  Timer m_firstAway;
};
