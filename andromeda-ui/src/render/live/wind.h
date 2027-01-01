#pragma once

#include <array>
#include <cstddef>

namespace live {

  // Smooth noise from 0 to 1, one hill or dip per unit.
  [[nodiscard]] double noise(double x) noexcept;
  [[nodiscard]] double noise(double x, double y) noexcept;
  // The same number from 0 to 1 for the same `n`.
  [[nodiscard]] double chance(double n) noexcept;

  // One wind for all that moves in it. It is calm for a while, then blows in puffs. Petals ride on it; wood follows it
  // late, swings past and settles.
  class Wind {
  public:
    static constexpr double kStep = 1.0 / 60.0; // s

    // Starts at `seconds`, already blowing as it does then.
    explicit Wind(double seconds);
    void step();

    [[nodiscard]] double seconds() const noexcept { return m_seconds; }
    // How hard it blows: about 0 in a calm, about 1 in a strong puff.
    [[nodiscard]] double blows() const noexcept { return m_blows; }
    [[nodiscard]] double rises() const noexcept { return m_rises; } // a second

    struct Bend {
      double bough = 0.0;
      double twig = 0.0;
    };
    // How far the wood was bent `late` seconds ago: the wind comes to it from the right.
    [[nodiscard]] Bend bend(double late) const noexcept;

    // Of what it carries: how far in screens, and the time it has turned and fallen for.
    struct Ride {
      double carried = 0.0;
      double turned = 0.0;
      double fallen = 0.0;
    };
    // `ago` seconds ago, less than a step.
    [[nodiscard]] Ride ride(double ago) const noexcept {
      return {
          m_ride.carried - m_pace.carried * ago, m_ride.turned - m_pace.turned * ago,
          m_ride.fallen - m_pace.fallen * ago
      };
    }

  private:
    static constexpr std::size_t kPast = 256; // steps

    double m_seconds;
    double m_blows = 0.0;
    double m_rises = 0.0;
    Bend m_bend;
    Bend m_speed;
    Ride m_ride;
    Ride m_pace; // a second
    std::array<Bend, kPast> m_past{};
    std::size_t m_last = 0;
  };

} // namespace live
