#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The user's alarms ("06:30 on weekdays"). No drawing, sound or clock of its own here: every call takes the time and
// the zone, so the rules run in a test. AlarmService drives it. An alarm follows the time of day: a new time zone or a
// set clock moves it, unlike a timer (countdown.h).
namespace alarms {

  using std::chrono::milliseconds;

  inline constexpr std::size_t kMost = 50;
  inline constexpr std::size_t kLongestName = 60; // characters
  inline constexpr int kLongestSnooze = 60;       // minutes
  inline constexpr std::uint8_t kEveryDay = 0x7F;

  // One round of ringing; then it snoozes by itself, this many times, before it counts as missed.
  inline constexpr milliseconds kRingFor = std::chrono::minutes(10);
  inline constexpr int kSelfSnoozes = 3;
  // An alarm that is later than this (the computer slept or was off) is missed; it does not ring any more.
  inline constexpr milliseconds kLate = std::chrono::minutes(10);
  // From quiet to full volume.
  inline constexpr milliseconds kGetLouderFor = std::chrono::minutes(1);

  // The time of day since the epoch, in the zone of the computer.
  struct Now {
    milliseconds wall{};
    const std::chrono::time_zone* zone = nullptr; // null = UTC
  };

  struct Settings {
    std::string name;      // empty when the user gave none
    int minute = 0;        // of the day: 390 is 06:30
    std::uint8_t days = 0; // bit 0 is Sunday; none = once, at the next such time
    bool on = true;
    int snooze = 9; // minutes; 0 = no snooze
    bool louder = true;
    std::string sound = "alarm"; // one of kSounds
    bool operator==(const Settings&) const = default;
  };

  struct Sound {
    std::string_view id;
    std::string_view event; // in the sound theme
  };
  inline constexpr Sound kSounds[] = {
      {"alarm", "alarm-clock-elapsed"},
      {"bell", "bell"},
      {"phone", "phone-incoming-call"},
  };

  enum class State : std::uint8_t {
    Waiting,
    Ringing,
    Snoozed,
  };

  struct Alarm : Settings {
    std::uint32_t id = 0;
    State state = State::Waiting;
    milliseconds next{};  // when it is due; zero while it is off
    milliseconds rings{}; // Ringing, Snoozed: the time it was set for
    milliseconds since{}; // Ringing: when this round began. Snoozed: when it rings again
    int selfSnoozes = 0;
    milliseconds last{}; // the newest time it was due, so a clock put back a little does not ring it twice
  };

  // An alarm that nobody heard, or nobody answered.
  struct Missed {
    std::uint32_t id = 0;
    std::string name;
    milliseconds at{};
    bool unanswered = false; // it rang to the end
  };

  struct Step {
    std::vector<std::uint32_t> rang;  // began to ring
    std::vector<std::uint32_t> quiet; // stopped by themselves: snoozed or missed
    std::vector<Missed> missed;
    bool changed = false;
  };

  // The first time after `after` that `settings` name; a time that a clock change skips comes at the change, and one
  // that a clock change repeats counts once.
  [[nodiscard]] milliseconds
  occurrence(const Settings& settings, milliseconds after, const std::chrono::time_zone* zone);

  // 0 to 1, how loud an alarm rings `ringing` after its round began.
  [[nodiscard]] float loudness(const Settings& settings, milliseconds ringing);

  class List {
  public:
    // The new alarm's id; nullopt for settings that make no sense or with kMost already set.
    std::optional<std::uint32_t> add(Settings settings, const Now& now);
    bool change(std::uint32_t id, Settings settings, const Now& now);
    bool remove(std::uint32_t id);
    // Answers one that rings, or ends its snooze. One that rings once goes off.
    bool stop(std::uint32_t id);
    bool snooze(std::uint32_t id, const Now& now);

    // What happened up to `now`.
    [[nodiscard]] Step advance(const Now& now);
    // When advance() has something to do next.
    [[nodiscard]] std::optional<milliseconds> nextChange() const;

    // When the next one starts to ring, a snoozed one again too.
    [[nodiscard]] std::optional<milliseconds> nextRing() const;

    // By the time of day.
    [[nodiscard]] std::vector<Alarm> sorted() const;
    [[nodiscard]] const Alarm* find(std::uint32_t id) const;
    [[nodiscard]] bool has(State state) const;

    [[nodiscard]] bool empty() const noexcept { return m_alarms.empty(); }
    [[nodiscard]] std::string store(const Now& now) const;
    [[nodiscard]] static List restore(std::string_view stored);
    // When the list was saved: a clock that shows an earlier time was not set yet.
    [[nodiscard]] milliseconds savedAt() const noexcept { return m_savedAt; }

  private:
    [[nodiscard]] Alarm* alarm(std::uint32_t id);

    std::vector<Alarm> m_alarms;
    std::uint32_t m_nextId = 1;
    milliseconds m_savedAt{};
  };

  // "6:30", "06:30 mon-fri Wake up", "7am daily", "18:15 sat,sun". Nullopt when it holds no time.
  [[nodiscard]] std::optional<Settings> typed(std::string_view text);
  // "06:30".
  [[nodiscard]] std::string clockText(int minute);
  // "mon", "tue"; their bits, and back. Nullopt for an unknown word.
  [[nodiscard]] std::vector<std::string> dayWords(std::uint8_t days);
  [[nodiscard]] std::optional<std::uint8_t> dayBits(std::string_view words);

} // namespace alarms
