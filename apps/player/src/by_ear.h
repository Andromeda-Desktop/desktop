#pragma once

#include <cstdint>
#include <optional>
#include <utility>

// Subtitles set right by ear: one press when a line is heard, one when it is seen, in either order. How late the
// fingers are does not matter, as they are as late both times.
class ByEar {
public:
  enum class Press : std::uint8_t { Heard, Seen };
  // `at`: the time in the film. After the second press: the seconds the subtitles have to move, more is later.
  [[nodiscard]] std::optional<double> press(Press press, double at) {
    if (!m_first || m_first->press == press) {
      m_first = First{.press = press, .at = at}; // the same again: the newer one counts
      return std::nullopt;
    }
    const double first = std::exchange(m_first, std::nullopt)->at;
    return press == Press::Seen ? first - at : at - first;
  }
  [[nodiscard]] std::optional<Press> waitsAfter() const { return m_first ? std::optional(m_first->press) : std::nullopt; }
  void forget() { m_first.reset(); }

private:
  struct First {
    Press press;
    double at;
  };
  std::optional<First> m_first;
};
