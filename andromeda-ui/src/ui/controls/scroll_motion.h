#pragma once

#include "motion/desk_motion.h"
#include "render/animation/animation.h"
#include "ui/controls/wheel_gain.h"

#include <cstddef>
#include <cstdint>
#include <functional>

class Node;

// The scroll position of one axis and everything that moves it (rulebook 7.7): a finger, the glide after it lifts, the
// give at the ends, wheel steps and pages. The owner lays out and draws at position().
class ScrollMotion {
public:
  // `shown` runs after each change of position(), outside of fit(); `moved` when offset() changed too.
  using ShownCallback = std::function<void(bool moved)>;
  // `owner` provides the animation manager and ends the motion when it is destroyed.
  ScrollMotion(Node& owner, ShownCallback shown);
  ScrollMotion(const ScrollMotion&) = delete;
  ScrollMotion& operator=(const ScrollMotion&) = delete;

  // Always within first() and last().
  [[nodiscard]] float offset() const noexcept { return m_offset; }
  // Where the content is drawn: past the range while an end gives way to a finger or springs back.
  [[nodiscard]] float position() const noexcept { return m_offset + m_overscroll; }
  // Where a running wheel step or page turn goes; otherwise offset().
  [[nodiscard]] float target() const noexcept { return m_target; }
  [[nodiscard]] float first() const noexcept { return m_first; }
  [[nodiscard]] float last() const noexcept { return m_last; }
  // fit() applies it. An owner that loads its content in parts moves the range and keeps the position.
  void setRange(float first, float last);
  // The length the give at an end approaches: the viewport on this axis.
  void setViewport(float extent) { m_viewport = extent; }
  // The position rests on multiples of `step`; 0 = anywhere.
  void setPageStep(float step);
  [[nodiscard]] float pageStep() const noexcept { return m_pageStep; }
  [[nodiscard]] std::size_t pageCount() const noexcept;

  // A touchpad, touch or drag moves the content by `delta` px, 1:1 within the range.
  void fingerMove(float delta);
  // Takes hold of the content where it is on screen.
  void fingerDown();
  // False when no finger holds the content.
  bool fingerUp();
  // A wheel step: a repeat adds to the one on its way. It goes farther the faster the wheel turns; `notches` is its
  // signed turn, 0 = a plain step.
  void step(float delta, float notches);
  // A key or a link brings `offset` into view. From more than two views away only the last view's length is travelled.
  void glideTo(float offset);
  void turnPage(long pages);
  void goToPage(std::size_t page);
  void jump(float offset);
  void stop();

  // For the owner's layout, without `shown`. fit() brings the position into a range that changed under a motion.
  void fit();
  void place(float offset);
  // The layout moved the content by `delta`: the position and whatever moves it go on from there.
  void shift(float delta);

private:
  // Rest: nothing moves the content. Glide: it slows down freely after a release. Settle: a spring brings it to a page
  // or back from past an end. Step: a spring brings it to m_target.
  enum class State : std::uint8_t { Rest, Finger, Glide, Settle, Step };
  void rest();
  void show(float position);
  void glide(float velocity);
  void settle(float target, float velocity, Threshold unit = Threshold::release());
  void settlePage(float velocity);
  [[nodiscard]] float clamp(float offset) const noexcept;
  [[nodiscard]] float bandDimension() const noexcept;

  Node& m_owner;
  ShownCallback m_shown;
  State m_state = State::Rest;
  std::uint32_t m_animation = 0;
  float m_offset = 0.0F;
  float m_overscroll = 0.0F; // signed px shown past the nearest end
  float m_target = 0.0F;
  float m_first = 0.0F;
  float m_last = 0.0F;
  float m_viewport = 0.0F;
  float m_pageStep = 0.0F;
  float m_finger = 0.0F; // where the finger would have the content without the give at the ends
  float m_gripOffset = 0.0F;
  float m_base = 0.0F; // what shift() moved since the finger took hold or the spring began: neither counts it
  desk::motion::VelocityTracker m_fingerSpeed;
  WheelGain m_wheelGain;
};
