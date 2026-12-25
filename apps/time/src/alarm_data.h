#pragma once

#include "dbus/name_owner_watch.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class SessionBus;
namespace sdbus {
  class IProxy;
}

// What a form sets on an alarm.
struct AlarmForm {
  std::string name;
  int minute = 7 * 60;   // of the day
  std::uint8_t days = 0; // bit 0 is Sunday; none = once
  bool on = true;
  int snooze = 9; // minutes; 0 = no snooze
  bool louder = true;
  std::string sound = "alarm";
  bool operator==(const AlarmForm&) const = default;
};

struct TimeAlarm : AlarmForm {
  enum class State : std::uint8_t { Waiting, Ringing, Snoozed };
  std::uint32_t id = 0;
  State state = State::Waiting;
  std::int64_t next = 0;  // when it is due; 0 while it is off
  std::int64_t until = 0; // Snoozed: when it rings again
};

// The shell's alarms over org.andromeda.Alarms1. The shell rings them, also while this app is closed.
class AlarmData {
public:
  enum class Stock : std::uint8_t { Loading, Ready, Failed };
  static constexpr const char* kSounds[] = {"alarm", "bell", "phone"};

  AlarmData(SessionBus& bus, std::function<void()> changed);
  ~AlarmData();

  [[nodiscard]] Stock stock() const noexcept { return m_stock; }
  // By the time of day.
  [[nodiscard]] const std::vector<TimeAlarm>& alarms() const noexcept { return m_alarms; }
  [[nodiscard]] const TimeAlarm* find(std::uint32_t id) const;
  // They ring on a computer that sleeps, too.
  [[nodiscard]] bool wakes() const noexcept { return m_wakes; }
  // The one that rings, else the one that snoozes, else the next one; null: none is on.
  [[nodiscard]] const TimeAlarm* first() const;

  // `done` gets why it did not happen, in words for the log; empty when it did, with the alarm's id.
  using Done = std::function<void(const std::string& failure, std::uint32_t id)>;
  void add(const AlarmForm& alarm, Done done);
  void change(std::uint32_t id, const AlarmForm& alarm, Done done);
  void remove(std::uint32_t id, Done done);
  void stop(std::uint32_t id, Done done);
  void play(const std::string& sound);

  // When an alarm set so rings next.
  [[nodiscard]] static std::int64_t nextRing(int minute, std::uint8_t days, std::int64_t now);
  // The answer of List; throws for text that is none.
  [[nodiscard]] static std::vector<TimeAlarm> read(const std::string& text);

private:
  void load();
  void loadWakes();
  void set(std::optional<std::uint32_t> id, const AlarmForm& alarm, Done done);
  void call(const char* method, std::uint32_t id, Done done);

  std::function<void()> m_changed;
  std::unique_ptr<sdbus::IProxy> m_proxy;
  NameOwnerWatch m_owner;
  Stock m_stock = Stock::Loading;
  std::vector<TimeAlarm> m_alarms;
  bool m_wakes = false;
  std::uint64_t m_loads = 0;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
