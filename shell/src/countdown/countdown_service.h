#pragma once

#include "core/timer_manager.h"
#include "countdown/countdown.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class ConfigService;
class IpcService;
class NotificationManager;

// Runs the user's timers: keeps them in the state file through a crash or a restart, and when one ends rings and shows
// a notification that stays until it is answered.
class CountdownService {
public:
  struct Hooks {
    // One round of the alarm sound.
    std::function<void()> ring;
    std::function<countdown::Clock()> clock = countdown::Clock::now;
    // Something on screen can show a notification.
    std::function<bool()> canPopUp = [] { return true; };
  };

  CountdownService(ConfigService& config, NotificationManager& notifications);

  // Loads the saved timers; one that ended while the shell was away shows as soon as it can.
  void initialize(Hooks hooks);
  void onSystemResumed() { check(); }
  void registerIpc(IpcService& ipc);

  std::optional<std::uint32_t> start(std::chrono::milliseconds total, std::string_view name);
  bool pause(std::uint32_t id);
  bool resume(std::uint32_t id);
  bool add(std::uint32_t id, std::chrono::milliseconds more);
  // Ends a timer, or answers one that rings.
  bool stop(std::uint32_t id);

  [[nodiscard]] const countdown::List& timers() const noexcept { return m_timers; }
  [[nodiscard]] countdown::Clock now() const { return m_hooks.clock(); }
  // The time a timer ends or ended, as the clock shows it.
  [[nodiscard]] std::string endText(const countdown::Item& timer) const;
  // "Tea", or "Timer for 10 minutes" without a name.
  [[nodiscard]] static std::string title(const countdown::Item& timer);
  // One that ended rings now: until it is answered, and a minute at most.
  [[nodiscard]] bool rings() const { return m_ringEnd.active(); }
  // A timer counts or rings, so the computer stays awake for it.
  [[nodiscard]] bool keepsAwake() const;

  // Runs on every change of the list, not on each second.
  void addChangeCallback(std::function<void()> callback) { m_changed.push_back(std::move(callback)); }

private:
  // One that ended before the shell went away and was not answered shows again, and rings on if it ended just now.
  void comeBack();
  void check();
  void arm();
  void save();
  void notifyChanged();
  void show(const countdown::Item& timer);
  void hide(std::uint32_t id);
  void ring();
  void stopRinging();

  ConfigService& m_config;
  NotificationManager& m_notifications;
  Hooks m_hooks;
  std::string m_bootId;
  countdown::List m_timers;
  bool m_ready = false;
  std::unordered_map<std::uint32_t, std::uint32_t> m_shown; // timer id -> its notification
  std::vector<std::function<void()>> m_changed;
  Timer m_next;
  Timer m_ringAgain;
  Timer m_ringEnd;
  Timer m_popUpWait;
  int m_popUpTries = 0;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
