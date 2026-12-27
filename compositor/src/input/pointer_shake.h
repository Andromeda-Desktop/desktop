#pragma once

#include <cstdint>
#include <vector>

namespace andromeda {

  // Tells a pointer shaken back and forth from ordinary motion: over the last moments it covers far more distance than
  // the box it stays in is wide. Fed with every pointer position; coordinates are layout pixels.
  class PointerShake {
  public:
    // Adds a position. True while the pointer is being shaken.
    bool move(uint32_t timeMsec, double x, double y);
    // Forgets the motion so far: a press, a grab or another device breaks a shake.
    void reset();

    [[nodiscard]] bool shaking() const { return m_shaking; }
    // The motion has begun to turn back on itself, so a shake may follow.
    [[nodiscard]] bool restless() const { return m_turns >= kRestlessTurns; }

  private:
    struct Point {
      uint32_t timeMsec = 0;
      double x = 0.0;
      double y = 0.0;
    };

    // The time a shake is looked for in.
    static constexpr uint32_t kWindowMsec = 600;
    // Positions closer together than this count as one, so an 8000 Hz mouse costs what a 125 Hz one does.
    static constexpr uint32_t kStepMsec = 8;
    // The box a shake covers at least, corner to corner. Smaller motion is a hand at work on something small.
    static constexpr double kMinExtent = 100.0;
    // How often the pointer crosses its box: this often starts a shake, and it goes on until it falls below the second.
    // The gap keeps a shake that slows down from ending and starting again.
    static constexpr double kStartTurns = 4.0;
    static constexpr double kKeepTurns = 2.0;
    static constexpr double kRestlessTurns = 2.0;

    std::vector<Point> m_points;
    double m_turns = 0.0; // the distance covered, in crossings of the box; 0 for a box under kMinExtent
    bool m_shaking = false;
  };

} // namespace andromeda
