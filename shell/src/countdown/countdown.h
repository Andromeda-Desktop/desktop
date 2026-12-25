#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The timers a user sets ("10 min for the tea"). No drawing, sound or wall time of its own here: every call takes the
// clocks, so the rules run in a test. CountdownService drives it.
namespace countdown {

  using std::chrono::milliseconds;

  inline constexpr milliseconds kShortest = std::chrono::seconds(1);
  inline constexpr milliseconds kLongest = std::chrono::hours(24);
  inline constexpr std::size_t kMostAtOnce = 20;
  inline constexpr std::size_t kLongestName = 60; // characters

  // `boot` counts through sleep and ignores a changed wall clock, but starts again at each boot. `wall` is the time of
  // day since the epoch, which carries a timer over a restart.
  struct Clock {
    milliseconds boot{};
    milliseconds wall{};
    [[nodiscard]] static Clock now();
  };

  enum class State : std::uint8_t {
    Running,
    Paused,
    Done, // reached zero, and nobody has answered it
  };

  struct Item {
    std::uint32_t id = 0;
    std::string name; // empty when the user gave none
    State state = State::Running;
    milliseconds total{};
    milliseconds left{}; // Paused: what is left
    Clock end;           // Running: when it ends. Done: when it ended
  };

  // Zero once it ended; what is left of a paused one stands still.
  [[nodiscard]] milliseconds left(const Item& item, const Clock& now);
  // Since a done one ended; zero for the others.
  [[nodiscard]] milliseconds late(const Item& item, const Clock& now);

  class List {
  public:
    // The new timer's id; nullopt outside kShortest..kLongest or with kMostAtOnce already set.
    std::optional<std::uint32_t> start(milliseconds total, std::string_view name, const Clock& now);
    bool pause(std::uint32_t id, const Clock& now);
    bool resume(std::uint32_t id, const Clock& now);
    // More time. A done timer counts again, from `more`.
    bool add(std::uint32_t id, milliseconds more, const Clock& now);
    bool stop(std::uint32_t id);

    // Turns the timers that reached zero to Done and returns their ids, the first to end first.
    std::vector<std::uint32_t> expire(const Clock& now);
    // The wall clock was set: the end times follow, the time left does not change. True when one moved.
    bool followWallClock(const Clock& now);

    // Done ones first, then running ones by their end, then paused ones by what is left.
    [[nodiscard]] std::vector<Item> sorted() const;
    [[nodiscard]] const Item* find(std::uint32_t id) const;
    [[nodiscard]] bool empty() const noexcept { return m_items.empty(); }
    [[nodiscard]] bool has(State state) const;
    // The boot time of the next end.
    [[nodiscard]] std::optional<milliseconds> nextEnd() const;

    // What the state file keeps, and back. In the same boot the ends stand as they were; after a restart they come from
    // the time of day.
    [[nodiscard]] std::string store(std::string_view bootId) const;
    [[nodiscard]] static List restore(std::string_view stored, std::string_view bootId, const Clock& now);

  private:
    [[nodiscard]] Item* item(std::uint32_t id);

    std::vector<Item> m_items;
    std::uint32_t m_nextId = 1;
  };

  // The id of this boot.
  [[nodiscard]] std::string bootId();

  // "timer 10 tea", "10 min", "1h 20", "90 sec".
  struct Typed {
    milliseconds total{};
    std::string name;
    bool named = false; // the text has the word "timer"
  };
  // `word` is "timer" in the user's language; the English word always works. Without the word only a bare time with a
  // unit counts: "10" and "5 m" stay a number and a length, and "10 min tea" a search.
  [[nodiscard]] std::optional<Typed> typed(std::string_view text, std::string_view word);
  // The text is the word or its start ("tim"): the user wants the timers there are, or a usual one.
  [[nodiscard]] bool asksForTimers(std::string_view text, std::string_view word);

  // What is left in the bar and on cards: "6:12", from an hour on "1h 04". Whole seconds, rounded up, so a timer shows
  // its full time at the start and 0:00 only once it ended.
  [[nodiscard]] std::string clockText(milliseconds left);
  // "10 minutes", "1 hour 20 minutes", "1 minute 30 seconds"; empty for no time.
  [[nodiscard]] std::string lengthText(milliseconds length);

} // namespace countdown
