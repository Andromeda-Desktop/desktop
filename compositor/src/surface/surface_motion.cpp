#include "surface/surface_motion.h"

#include "core/animation.h"
#include "design_tokens.h"
#include "settings/animation_settings.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace andromeda {

  namespace {

    using Curve = SurfaceMotion::Curve;

    // 0..1 at `cycles` periods since the loop started.
    double waveLevel(SurfaceMotion::Wave wave, double cycles, uint32_t seed) {
      constexpr double kTau = 2.0 * std::numbers::pi;
      if (wave == SurfaceMotion::Wave::Sine) {
        return 0.5 - 0.5 * std::cos(kTau * cycles);
      }
      // Two incommensurate sines per seed: no visible repeat, smooth at any frame rate.
      const double s = static_cast<double>(seed);
      const double carrier = std::sin(kTau * cycles * (1.0 + 0.33 * static_cast<double>(seed % 5)) + s * 2.1);
      const double envelope = 0.65 + 0.35 * std::sin(kTau * cycles * 0.45 + s);
      return std::clamp(0.5 + 0.5 * carrier * envelope, 0.0, 1.0);
    }

    // A spring ends once the rest of it cannot be seen, so a faded surface stops costing frames.
    double endThreshold(SurfaceMotion::Property property) {
      using Property = SurfaceMotion::Property;
      switch (property) {
      case Property::Translate:
      case Property::Clip:
      case Property::Radius:
      case Property::Corners:
      case Property::Join:
        return kSpringEndPx;
      case Property::Scale:
      case Property::Rotation:
        return kSpringEndPx / 500.0; // the edge of a surface 1000 px wide
      default:
        return kSpringEndLevel;
      }
    }

  } // namespace

  bool SurfaceMotion::isSpring(Curve curve) { return curve != Curve::None; }

  desk::motion::SpringConfig SurfaceMotion::springConfig(Curve curve) {
    const Tokens::Spring* token = &Tokens::springMove;
    switch (curve) {
    case Curve::SpringSnappy: token = &Tokens::springSnap; break;
    case Curve::SpringBouncy:
    case Curve::SpringOpen: token = &Tokens::springOpen; break;
    case Curve::SpringClose: token = &Tokens::springClose; break;
    case Curve::SpringIslandExpand: token = &Tokens::springMorph; break;
    case Curve::SpringIslandCollapse: token = &Tokens::springCollapse; break;
    case Curve::SpringPage: token = &Tokens::springPage; break;
    case Curve::SpringPress: token = &Tokens::springPress; break;
    case Curve::SpringRelease: token = &Tokens::springRelease; break;
    case Curve::EaseNormal:
    case Curve::EaseSlow:
    case Curve::SpringEffects: token = &Tokens::springFade; break;
    case Curve::EaseFast:
    case Curve::SpringEffectsFast: token = &Tokens::springFadeOut; break;
    case Curve::SpringAdapt: token = &Tokens::springAdapt; break;
    default: break;
    }
    return motionSpring(*token);
  }

  SurfaceMotion::SurfaceMotion() {
    m_values[static_cast<std::size_t>(Property::Scale)] = {1.0, 0.0, 0.0, 0.0};
    m_values[static_cast<std::size_t>(Property::Opacity)] = {1.0, 0.0, 0.0, 0.0};
  }

  const SurfaceMotion::Value& SurfaceMotion::value(Property property) const {
    return m_values[static_cast<std::size_t>(property)];
  }

  const SurfaceMotion::Value& SurfaceMotion::target(Property property) const {
    const Track& track = m_tracks[static_cast<std::size_t>(property)];
    return track.running ? track.to : value(property);
  }

  bool SurfaceMotion::animating() const {
    for (const Track& track : m_tracks) {
      if (track.running) {
        return true;
      }
    }
    return false;
  }

  bool SurfaceMotion::settling() const {
    return std::ranges::any_of(m_tracks, [](const Track& track) { return track.running && !track.loop; });
  }

  bool SurfaceMotion::looping() const {
    return std::ranges::any_of(m_tracks, [](const Track& track) { return track.running && track.loop; });
  }

  void SurfaceMotion::loop(
      uint32_t serial, Property property, Wave wave, uint32_t periodMs, uint32_t seed, const Value& high
  ) {
    const auto index = static_cast<std::size_t>(property);
    Track& track = m_tracks[index];
    // A loop that replaces a loop keeps its low end, not the mid-cycle value.
    const Value low = track.running && track.loop ? track.low : m_values[index];
    finish(track, Reason::Retargeted);
    track = Track{};
    track.serial = serial;
    track.running = true;
    MotionStarts::note();
    track.loop = true;
    track.wave = wave;
    track.periodMs = std::clamp<uint32_t>(periodMs, 100, 60000);
    track.seed = seed;
    track.low = low;
    track.to = high;
  }

  void SurfaceMotion::finish(Track& track, Reason reason) {
    if (!track.running) {
      return;
    }
    track.running = false;
    m_events.push_back({.kind = Event::Kind::Done, .serial = track.serial, .reason = reason});
  }

  void SurfaceMotion::set(Property property, const Value& value) {
    const auto index = static_cast<std::size_t>(property);
    finish(m_tracks[index], Reason::Cancelled);
    m_values[index] = value;
  }

  void SurfaceMotion::animate(uint32_t serial, Property property, Curve curve, const Value& to) {
    const auto index = static_cast<std::size_t>(property);
    Track& track = m_tracks[index];
    const Value& current = m_values[index];
    if (curve == Curve::None) {
      finish(track, Reason::Cancelled);
      m_values[index] = to;
      m_events.push_back({.kind = Event::Kind::Started, .serial = serial, .reason = Reason::Finished});
      m_events.push_back({.kind = Event::Kind::Done, .serial = serial, .reason = Reason::Finished});
      return;
    }

    const bool keepVelocity = track.running && !track.loop && isSpring(track.curve) && isSpring(curve);
    finish(track, Reason::Retargeted);
    for (std::size_t i = 0; i < 4; ++i) {
      if (keepVelocity) {
        const desk::motion::Spring& old = track.springs[i];
        track.springs[i] = desk::motion::Spring(old.value(), to[i], springConfig(curve), old.velocity());
      } else {
        track.springs[i] = desk::motion::Spring(current[i], to[i], springConfig(curve));
      }
      track.springs[i].setThreshold(endThreshold(property));
    }
    track.loop = false;
    track.curve = curve;
    track.serial = serial;
    track.running = true;
    MotionStarts::note();
    track.started = false;
    track.stepOnStart = keepVelocity;
    track.to = to;
  }

  bool SurfaceMotion::tick(double nowMs) {
    const double frameStepMs = m_lastTickMs ? AnimatedValue::clockStep(nowMs - *m_lastTickMs) : 0.0;
    m_lastTickMs = nowMs;
    bool changed = false;
    for (std::size_t index = 0; index < kPropertyCount; ++index) {
      Track& track = m_tracks[index];
      if (!track.running) {
        continue;
      }
      if (track.loop) {
        if (!track.started) {
          track.started = true;
          track.startMs = nowMs;
          m_events.push_back({.kind = Event::Kind::Started, .serial = track.serial, .reason = Reason::Finished});
        }
        const double cycles = (nowMs - track.startMs) / static_cast<double>(track.periodMs);
        const double t = waveLevel(track.wave, cycles, track.seed);
        for (std::size_t i = 0; i < 4; ++i) {
          m_values[index][i] = track.low[i] + (track.to[i] - track.low[i]) * t;
        }
        changed = true;
        continue;
      }
      double stepMs = frameStepMs;
      if (!track.started) {
        track.started = true;
        double leadMs = 0.0;
        if (!track.stepOnStart) {
          stepMs = leadMs = AnimatedValue::firstStep();
        }
        m_events.push_back(
            {.kind = Event::Kind::Started, .serial = track.serial, .reason = Reason::Finished, .leadMs = leadMs}
        );
      }

      Value& value = m_values[index];
      bool settled = true;
      for (std::size_t i = 0; i < 4; ++i) {
        value[i] = track.springs[i].step(stepMs / 1000.0);
        settled = settled && track.springs[i].settled();
      }
      changed = true;
      if (settled) {
        value = track.to;
        finish(track, Reason::Finished);
      }
    }
    return changed;
  }

  std::vector<SurfaceMotion::Event> SurfaceMotion::takeEvents() { return std::exchange(m_events, {}); }

  CoverTransform contentCoverTransform(const SurfaceMotion::Value& clip, const ContentCover& cover) {
    // Below this the content of a sheet that grows out of a small pill is noise.
    constexpr double kFloor = 0.2;
    const auto& [x, y, width, height] = cover.rect;
    if (cover.edge == ContentCover::Edge::None || clip[2] <= 0.0 || clip[3] <= 0.0 || width <= 0.0 || height <= 0.0) {
      return {};
    }
    double scale = std::clamp(std::max(clip[2] / width, clip[3] / height), kFloor, 1.0);
    // Less than half a pixel short shows as 1: resampling at 0.999 would smear 1 px lines.
    if ((1.0 - scale) * std::max(width, height) < 0.5) {
      scale = 1.0;
    }
    const double alongX = cover.edge == ContentCover::Edge::Left ? 0.0
        : cover.edge == ContentCover::Edge::Right                ? 1.0
                                                                 : 0.5;
    const double alongY = cover.edge == ContentCover::Edge::Top ? 0.0
        : cover.edge == ContentCover::Edge::Bottom              ? 1.0
                                                                : 0.5;
    return {
        .scale = scale,
        .x = clip[0] + clip[2] * alongX - scale * (x + width * alongX),
        .y = clip[1] + clip[3] * alongY - scale * (y + height * alongY)
    };
  }

} // namespace andromeda
