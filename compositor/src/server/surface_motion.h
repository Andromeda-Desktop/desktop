#pragma once

#include "motion/desk_motion.h"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace andromeda {

  // The animated properties of one dsk_surface_v1. Pure logic: no Wayland, no scene.
  class SurfaceMotion {
  public:
    // Values match dsk_surface_v1.property.
    enum class Property : uint8_t {
      Translate, Scale, Opacity, Clip, Radius, Elevation, Liquid, Stroke, Tint, Join, Fill, FillDense, Blur, Solo, Rotation, Corners, Glass,
      SoftRim, Role, Group
    };
    // Values match dsk_surface_v1.curve.
    enum class Curve : uint8_t {
      None, SpringStandard, SpringSnappy, SpringBouncy, EaseFast, EaseNormal, EaseSlow, SpringOpen, SpringClose,
      SpringIslandExpand, SpringIslandCollapse, SpringPage, SpringPress, SpringRelease, SpringEffects, SpringEffectsFast,
      SpringAdapt
    };
    enum class Reason : uint8_t { Finished, Retargeted, Cancelled };
    // Values match dsk_shape_v1.wave.
    enum class Wave : uint8_t { Sine, Noise };
    struct LoopSpec {
      Wave wave = Wave::Sine;
      uint32_t periodMs = 1000;
      uint32_t seed = 0;
    };
    static constexpr std::size_t kPropertyCount = static_cast<std::size_t>(Property::Group) + 1;
    static constexpr std::size_t kCurveCount = static_cast<std::size_t>(Curve::SpringAdapt) + 1;

    using Value = std::array<double, 4>;

    struct Event {
      enum class Kind : uint8_t { Started, Done } kind;
      uint32_t serial;
      Reason reason;
      double leadMs = 0.0; // Started: how long before its tick the value left its start
    };

    static bool isSpring(Curve curve);
    static desk::motion::SpringConfig springConfig(Curve curve);

    SurfaceMotion();

    [[nodiscard]] const Value& value(Property property) const;
    // Where the property ends: the running animation's target, else the current value.
    [[nodiscard]] const Value& target(Property property) const;
    [[nodiscard]] bool animating() const;
    // A spring runs: it needs frames until it settles. Loops need frames only while their surface shows.
    [[nodiscard]] bool settling() const;
    [[nodiscard]] bool looping() const;

    // Jumps; a running animation on the property ends as Cancelled.
    void set(Property property, const Value& value);
    // Starts from the current value; a spring already running on the property keeps its velocity.
    void animate(uint32_t serial, Property property, Curve curve, const Value& to);
    // Repeats between the current value and `high` until a set, animate or loop on the property replaces it.
    void loop(uint32_t serial, Property property, Wave wave, uint32_t periodMs, uint32_t seed, const Value& high);
    // Advances to `nowMs` (the frame clock). The first tick after animate() is the animation's start frame; it lies
    // AnimatedValue::firstStep() after the start value. Returns true when a value changed.
    bool tick(double nowMs);
    // Started and Done events since the last call, in order.
    std::vector<Event> takeEvents();

  private:
    struct Track {
      Curve curve = Curve::None;
      uint32_t serial = 0;
      bool running = false;
      bool started = false;
      // A retarget moves by the frame's gap on its start frame; a fresh animation by the first step.
      bool stepOnStart = false;
      Value to{};
      std::array<desk::motion::Spring, 4> springs{};
      // A loop: value = low + (to - low) * wave(elapsed / period), from the start frame on.
      bool loop = false;
      Wave wave = Wave::Sine;
      uint32_t periodMs = 1000;
      uint32_t seed = 0;
      double startMs = 0.0;
      Value low{};
    };

    void finish(Track& track, Reason reason);

    std::array<Value, kPropertyCount> m_values{};
    std::array<Track, kPropertyCount> m_tracks{};
    std::optional<double> m_lastTickMs;
    std::vector<Event> m_events;
  };

  // dsk_surface_v1.set_content_cover: where the surface's content rests, and the clip edge it is pinned to.
  struct ContentCover {
    // Values match dsk_surface_v1.cover_edge.
    enum class Edge : uint8_t { None, Top, Right, Bottom, Left };
    Edge edge = Edge::None;
    SurfaceMotion::Value rect{}; // x, y, width, height, surface-local
  };

  // A surface-local point p of the buffer is shown at scale * p + (x, y).
  struct CoverTransform {
    double scale = 1.0;
    double x = 0.0;
    double y = 0.0;
  };

  // The content in `cover.rect` scaled to cover `clip`, never above its own size, its facing edge middle on the clip's.
  CoverTransform contentCoverTransform(const SurfaceMotion::Value& clip, const ContentCover& cover);

} // namespace andromeda
