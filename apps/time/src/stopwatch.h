#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A stopwatch that keeps when it was started and counts nothing: it goes on while the app is closed, while the computer
// sleeps and over a restart.
class Stopwatch {
public:
  using Length = std::chrono::milliseconds;

  // Now, on the clock that counts through sleep and on the wall's: the first starts again with the
  // computer.
  struct Moment {
    std::string computerStart; // tells one run of the computer from the next
    Length boot{};
    Length wall{};
  };
  [[nodiscard]] static Moment now();

  static constexpr std::size_t kMostLaps = 200;

  [[nodiscard]] bool running() const noexcept { return m_since.has_value(); }
  [[nodiscard]] bool fresh() const noexcept { return !running() && m_before == Length::zero(); }
  [[nodiscard]] Length at(const Moment& now) const;
  // The lap that is under way.
  [[nodiscard]] Length lapAt(const Moment& now) const;
  // The whole time at the end of each lap.
  [[nodiscard]] const std::vector<Length>& laps() const noexcept { return m_laps; }
  [[nodiscard]] Length lap(std::size_t index) const;
  // The fastest and the slowest lap; nullopt until there are three, or when all took as long.
  [[nodiscard]] std::optional<std::pair<std::size_t, std::size_t>> extremes() const;

  void start(const Moment& now);
  void pause(const Moment& now);
  // Only while it runs, up to kMostLaps.
  void endLap(const Moment& now);
  void reset();

  [[nodiscard]] nlohmann::json save() const;
  // What save() gave; a fresh one from anything else.
  [[nodiscard]] static Stopwatch read(const nlohmann::json& saved);

  // "0:12.4", from an hour on "1:04:09.2": a tenth shows once it is over.
  [[nodiscard]] static std::string text(Length length);
  // The same without the tenths.
  [[nodiscard]] static std::string seconds(Length length);

private:
  Length m_before{};             // up to the last pause
  std::optional<Moment> m_since; // the last start
  std::vector<Length> m_laps;
};
