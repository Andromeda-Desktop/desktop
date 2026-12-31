#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

// What the eye in the bar does (rulebook 8, Show Desktop): it rests in the logo's smile, and with "Moves on Its Own" it
// looks around now and then, watches the pointer on the bar, turns to a notification, gets sleepy, wakes up, shuts its
// eyes beside a password box and is happy about something finished. No drawing and no clock of its own: the caller says
// what happened and what time it is (milliseconds), reads the pose, and calls advance() again at wakeAt().
// ShowDesktopWidget moves the eye from pose to pose.

enum class BarEyeFace : std::uint8_t {
  Smile, // the logo's closed smile: at rest
  Open,
  Wide,
  Sleepy, // half shut
  Heavy,  // nearly shut
  Asleep,
  Shut,
  Happy,
};

struct BarEyePose {
  BarEyeFace face = BarEyeFace::Smile;
  // Where it looks: along the bar, -1 to its start and 1 to its end; and from the bar into the screen, 0 to 1.
  float along = 0.0F;
  float inward = 0.0F;
  // Each new count is one blink.
  std::uint32_t blinks = 0;
  bool operator==(const BarEyePose&) const = default;
};

// Where the eye stands on the bar. In a corner it looks around into the screen, not off it.
enum class BarEyePlace : std::uint8_t { Start, Middle, End };

class BarEyeMind {
public:
  // moves: "Moves on Its Own". Without it only hover() counts.
  explicit BarEyeMind(bool moves) : m_moves(moves) {}

  // Nothing but hover() moves it: Reduce Motion, a fullscreen window, a quiet desktop.
  void setStill(bool still, double now);
  void setPlace(BarEyePlace place) noexcept { m_place = place; }

  // The pointer is on the eye.
  void hover(bool hovered, double now);
  // The pointer moved on the bar, that far from the eye (barEyeAim), or left the bar.
  void pointer(float along, double now);
  void pointerLeft(double now);
  // The user touched nothing for a second, or came back.
  void resting(bool resting, double now);
  void notice(float along, float inward, double now);
  void prompt(bool open, double now);
  void done(double now);
  // A minute of the clock went by; the bar draws the new time then anyway, so this costs no wake-up.
  void minute(int hour, double now);

  void advance(double now);
  // Empty = nothing happens until the next call: it needs no timer and no frame.
  [[nodiscard]] std::optional<double> wakeAt() const noexcept;
  [[nodiscard]] const BarEyePose& pose() const noexcept { return m_pose; }

  enum class Toward : std::uint8_t { Ahead, Aim, Back };
  struct Step {
    double atMs;
    BarEyeFace face;
    Toward toward = Toward::Ahead;
    bool blink = false;
  };

private:
  // Act: what gives way to the pointer. Event: what plays to its end.
  enum class Kind : std::uint8_t { Act, Event };

  [[nodiscard]] bool free() const noexcept { return m_moves && !m_still && !m_hovered && !m_prompt; }
  void play(std::span<const Step> steps, Kind kind, float along, float inward, double now);
  void take(const Step& step);
  void stop();
  // The pose without a play.
  void settle(double now);

  BarEyePose m_pose;
  BarEyePlace m_place = BarEyePlace::Middle;
  bool m_moves = false;
  bool m_still = false;
  bool m_hovered = false;
  bool m_prompt = false;
  bool m_asleep = false;

  std::span<const Step> m_steps;
  std::size_t m_step = 0;
  double m_since = 0.0;
  Kind m_kind = Kind::Act;
  float m_aimAlong = 0.0F;
  float m_aimInward = 0.0F;

  // It watches a pointer until then.
  std::optional<double> m_watchUntil;
  float m_watchAlong = 0.0F;
  // Nobody touched anything: it falls asleep then.
  std::optional<double> m_sleepAt;
  int m_minutes = 0;
  std::size_t m_gap = 0;
};

// How far the eye turns for something `distance` pixels along the bar from it, -1 to 1, in steps: a pointer that goes
// along the bar moves the eye a few times, not on every event.
[[nodiscard]] float barEyeAim(float distance, float scale) noexcept;
// `middle`: the eye's middle on a bar of `length`.
[[nodiscard]] BarEyePlace barEyePlace(float middle, float length) noexcept;
