#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

// The brightness that the shell lowered by itself (the idle dim, the low-power step) and owes back to each display. It
// is kept as text ("from to display" per line, in ten-thousandths), so a shell that starts after a crash can still give
// it back. A level that is not where the shell left it was moved by someone else, and theirs stays.
class DimmedLevels {
public:
  // The level before the shell lowered it, and the level it was left at.
  struct Level {
    float from = 0.0F;
    float to = 0.0F;
  };

  static constexpr float kLowPowerStep = 0.1F;
  // Neither it nor the idle dim goes below the user's minimum brightness.
  [[nodiscard]] static constexpr float lowPower(float from, float minimum) {
    return std::max({kLowPowerStep, minimum, from - kLowPowerStep});
  }

  // Whether a display at `level` is still where the shell left it, at `left`.
  [[nodiscard]] static bool untouched(float level, float left) { return std::abs(level - left) < 0.02F; }

  // Two dims of one display that follow each other (the idle dim after the low-power step), in either order, make one
  // from the first level to the last. Otherwise the display was moved in between, and the dim that is here stays.
  void add(const std::string& display, Level dim) {
    const auto [it, added] = m_levels.try_emplace(display, dim);
    if (added) {
      return;
    }
    if (untouched(it->second.from, dim.to)) {
      it->second.from = dim.from;
    } else if (untouched(it->second.to, dim.from)) {
      it->second.to = dim.to;
    }
  }

  // The level that a display at `level` gets back, once; nullopt when it is owed none or someone moved it.
  [[nodiscard]] std::optional<float> take(const std::string& display, float level) {
    const auto it = m_levels.find(display);
    if (it == m_levels.end()) {
      return std::nullopt;
    }
    const Level owed = it->second;
    m_levels.erase(it);
    return untouched(level, owed.to) ? std::optional(owed.from) : std::nullopt;
  }

  [[nodiscard]] bool empty() const noexcept { return m_levels.empty(); }

  [[nodiscard]] std::string text() const {
    std::string out;
    for (const auto& [display, level] : m_levels) {
      out += std::to_string(std::lround(level.from * kScale))
          + " "
          + std::to_string(std::lround(level.to * kScale))
          + " "
          + display
          + "\n";
    }
    return out;
  }

  void read(std::string_view text) {
    while (!text.empty()) {
      const std::size_t end = text.find('\n');
      std::string_view line = text.substr(0, end);
      text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
      const auto from = number(line);
      const auto to = number(line);
      if (from.has_value() && to.has_value() && !line.empty()) {
        m_levels.insert_or_assign(std::string(line), Level{.from = *from, .to = *to});
      }
    }
  }

private:
  static constexpr float kScale = 10'000.0F;

  // Takes a level and the space after it off the front of `line`.
  [[nodiscard]] static std::optional<float> number(std::string_view& line) {
    int value = 0;
    const auto [end, error] = std::from_chars(line.data(), line.data() + line.size(), value);
    if (error != std::errc{} || end == line.data() + line.size() || *end != ' ' || value < 0 || value > 10'000) {
      return std::nullopt;
    }
    line.remove_prefix(static_cast<std::size_t>(end - line.data()) + 1);
    return static_cast<float>(value) / kScale;
  }

  std::map<std::string, Level> m_levels;
};
