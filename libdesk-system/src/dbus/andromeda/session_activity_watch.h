#pragma once

#include <functional>
#include <optional>
#include <memory>
#include <string>
#include <vector>

class SessionBus;

namespace sdbus {
  class IProxy;
}

// The compositor's bus name; ANDROMEDA_COMPOSITOR_BUS_NAME names another one (a nested or headless compositor).
[[nodiscard]] std::string compositorBusName();

// Follows the compositor's session phase (Compositor1.Apps `Activity`). The compositor holds each system sleep until
// the session is locked or the shell sends dsk_shell_v1.sleep_ready, so listeners hear a sleep before it starts.
class SessionActivityWatch {
public:
  using SleepListener = std::function<void(bool sleeping)>;
  using ChangeListener = std::function<void()>;

  explicit SessionActivityWatch(SessionBus& bus);
  ~SessionActivityWatch();

  SessionActivityWatch(const SessionActivityWatch&) = delete;
  SessionActivityWatch& operator=(const SessionActivityWatch&) = delete;

  // Runs on each change into "sleeping" or "sleeping-locked" (true) and out of them (false).
  void addSleepListener(SleepListener listener);
  [[nodiscard]] bool sleeping() const noexcept { return m_sleeping; }
  // Runs on each change of Compositor1.Apps DriversAwake: false before a sleep starts, true once every driver has
  // resumed, which is later than the end of the session's sleep when a driver hangs.
  void addDriversListener(SleepListener listener) { m_driversListeners.push_back(std::move(listener)); }
  // Compositor1.Apps Presenting: an app captures the screen, or an output mirrors another (a projector). nullopt
  // until the compositor answers, and on a compositor without the interface.
  [[nodiscard]] std::optional<bool> presenting() const noexcept { return m_presenting; }
  // Runs on each change into "idle" (true) and out of it (false).
  void addIdleListener(SleepListener listener) { m_idleListeners.push_back(std::move(listener)); }
  // Runs after Presenting changes.
  void addChangeListener(ChangeListener listener) { m_changeListeners.push_back(std::move(listener)); }

private:
  void apply(const std::string& activity);
  void applyPresenting(bool presenting);
  void applyDriversAwake(bool awake);

  std::unique_ptr<sdbus::IProxy> m_apps;
  std::vector<SleepListener> m_listeners;
  std::vector<SleepListener> m_driversListeners;
  bool m_driversAwake = true;
  std::vector<ChangeListener> m_changeListeners;
  std::vector<SleepListener> m_idleListeners;
  bool m_sleeping = false;
  bool m_idle = false;
  std::optional<bool> m_presenting;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
