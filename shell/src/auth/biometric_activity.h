#pragma once

#include <cstdint>

// What a face or fingerprint check is doing now; the lock screen's unlock glyphs follow it (rulebook 9.15).
enum class BiometricActivity : std::uint8_t {
  // Listening, waiting or off: the glyph rests.
  Idle,
  // The camera looks for a face, or a finger is on the sensor.
  Active,
  Match,
  // A face or finger that was judged and not recognised.
  Miss,
};
