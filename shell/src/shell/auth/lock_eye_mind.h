#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

struct AuthPlacement;

// What the logo's eye does on the lock screen (rulebook 9.15): it peeks over the edges of the screen, looks at the
// pointer, shuts its eyes while a password is typed, shakes its head at a wrong one and leaves smiling. No drawing and
// no clock of its own: the caller says what happened and what time it is (milliseconds), reads the pose, and calls
// advance() again at wakeAt(). LockEye moves the eye from pose to pose.
//
// The password: it hears that something is typed, never what or how much.

enum class EyePlace : std::uint8_t {
  BottomLeft,
  TopLeft,
  BottomRight,
  // On the bottom edge under the password field.
  Field,
};

enum class EyeLook : std::uint8_t { Ahead, Left, Right, Pointer, Field };

struct EyePose {
  bool up = false;
  EyePlace place = EyePlace::BottomLeft;
  EyeLook look = EyeLook::Ahead;
  // The eyes are shut tight; `smile`: the logo's own closed smile.
  bool shut = false;
  bool smile = false;
  // Each new count is one blink, and one shake of the head.
  std::uint32_t blinks = 0;
  std::uint32_t shakes = 0;
  bool operator==(const EyePose&) const = default;
};

class LockEyeMind {
public:
  // still: Reduce Motion or animations off; it only shows while a password is typed and does not move.
  // idle: it may come up on its own and for the pointer (off in power saver).
  void setLimits(bool still, bool idle, double now);
  // The lock screen has come up, or the computer woke on it.
  void arrive(double now);
  // The pointer moved; `beside` = the place it is at, which is not where the eye comes up then.
  void pointer(std::optional<EyePlace> beside, double now);
  void typing(bool typing, double now);
  void reject(double now);
  void accept(double now);
  // Nothing of the lock screen shows: away at once, until arrive() or a typed password.
  void hide();

  void advance(double now);
  // Empty = nothing happens until the next call: it needs no timer and no frame.
  [[nodiscard]] std::optional<double> wakeAt() const noexcept;
  [[nodiscard]] const EyePose& pose() const noexcept { return m_pose; }

private:
  enum class Mode : std::uint8_t { Away, Visit, Follow, Guard, Settle, Leaving, Gone };

  void raise(Mode mode, EyePlace place, double now);
  void leave(double now);
  void plan(double now, double delay);
  [[nodiscard]] EyePlace nextPlace(std::optional<EyePlace> taken);
  [[nodiscard]] bool wanders() const noexcept { return m_idle && !m_still; }

  EyePose m_pose;
  Mode m_mode = Mode::Away;
  bool m_still = false;
  bool m_idle = true;
  bool m_typing = false;
  double m_since = 0.0;
  // When the mode ends; in a visit, when its next step comes.
  double m_until = 0.0;
  std::size_t m_step = 0;
  std::optional<double> m_leftAt;
  std::optional<double> m_nextVisit;
  // Visits left before it stays away until somebody does something.
  int m_visits = 0;
  int m_places = 0;
};

// Pixels per unit of the logo's artwork: the eye is as large as on the logo above the clock.
[[nodiscard]] float lockEyeUnit(float outputH, float scale) noexcept;

// Where a place is on the output: on its top or bottom edge, `x` = the eye's middle.
struct EyeSpot {
  bool top = false;
  float x = 0.0F;
  bool operator==(const EyeSpot&) const = default;
};
// ownerMessage: the two lines under the hint are there. The bottom edge is the on-screen keyboard's while it is open.
[[nodiscard]] EyeSpot
lockEyeSpot(EyePlace place, const AuthPlacement& on, float outputW, float scale, bool ownerMessage) noexcept;

// How far the pupils go to look from the eye at a point `dx`, `dy` pixels away, in artwork units.
struct EyeGaze {
  float x = 0.0F;
  float y = 0.0F;
};
[[nodiscard]] EyeGaze lockEyeGaze(float dx, float dy, float unit) noexcept;
