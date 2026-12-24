#pragma once

#include "alarm/alarm.h"
#include "core/timer_manager.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class ConfigService;
class IpcService;
class NotificationManager;

// Runs the user's alarms: keeps them in the state file, rings on time with the Time app closed, and says which alarm
// the computer missed and why. It does not wake a computer that sleeps.
class AlarmService {
public:
  // What the clocks say. `boot` counts through sleep, `awake` does not.
  struct Clock {
    alarms::milliseconds wall{};
    alarms::milliseconds boot{};
    alarms::milliseconds awake{};
    const std::chrono::time_zone* zone = nullptr;
    [[nodiscard]] static Clock now();
  };

  struct Hooks {
    // One round of a sound (an event of the sound theme), 0 to 1 loud.
    std::function<void(const std::string& event, float gain)> ring;
    std::function<Clock()> clock = Clock::now;
    // Something on screen can show a notification.
    std::function<bool()> canPopUp = [] { return true; };
  };

  AlarmService(ConfigService& config, NotificationManager& notifications);

  // Loads the saved alarms and tells about those that passed while the shell was away.
  void initialize(Hooks hooks);
  void onSystemResumed() { check(); }
  void registerIpc(IpcService& ipc);

  std::optional<std::uint32_t> add(alarms::Settings settings);
  bool change(std::uint32_t id, alarms::Settings settings);
  bool remove(std::uint32_t id);
  bool stop(std::uint32_t id);
  bool snooze(std::uint32_t id);
  // Plays a sound once, for a list of sounds to choose from.
  bool tryOut(const std::string& sound) const;

  [[nodiscard]] const alarms::List& alarms() const noexcept { return m_alarms; }
  // The alarms that ring now.
  [[nodiscard]] std::vector<alarms::Alarm> ringing() const;
  // One rings or is snoozed, so the computer stays awake for it.
  [[nodiscard]] bool keepsAwake() const;

  // The list as JSON, and settings from it: `fields` changes only what it names. Throws std::invalid_argument.
  [[nodiscard]] nlohmann::json json() const;
  [[nodiscard]] static alarms::Settings settingsFrom(const nlohmann::json& fields, alarms::Settings settings);

  void addChangeCallback(std::function<void()> callback) { m_changed.push_back(std::move(callback)); }

private:
  // Why an alarm was missed.
  enum class Reason : std::uint8_t { Unanswered, Off, SignedOut, Asleep, Other };

  void comeBack();
  void check();
  void arm();
  void changed();
  void save();
  void show(const alarms::Alarm& alarm);
  void showMissed(const alarms::Missed& missed, Reason reason);
  void hide(std::uint32_t id);
  void ring();
  void followRinging();
  [[nodiscard]] alarms::Now now() const;
  [[nodiscard]] std::string timeText(alarms::milliseconds at) const;

  ConfigService& m_config;
  NotificationManager& m_notifications;
  Hooks m_hooks;
  alarms::List m_alarms;
  bool m_ready = false;
  bool m_cameBack = false;
  // The last check, to tell sleep from a clock that was set.
  Clock m_checked;
  // Until when a clock before the saved time counts as not set yet, on the boot clock.
  std::optional<alarms::milliseconds> m_waitForClock;
  std::unordered_map<std::uint32_t, std::uint32_t> m_shown; // alarm id -> its notification
  std::vector<std::function<void()>> m_changed;
  Timer m_next;
  Timer m_ringAgain;
  Timer m_popUpWait;
  int m_popUpTries = 0;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
