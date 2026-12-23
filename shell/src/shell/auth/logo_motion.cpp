#include "shell/auth/logo_motion.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace {

  constexpr float kPi = std::numbers::pi_v<float>;
  // One gravity for every fall and hop, so the eye keeps one weight. Units / s^2.
  constexpr float kGravity = 6200.0F;
  // Where the eye's underside comes to rest: on the ground beside the A, and on its crossbar.
  constexpr float kGround = 468.0F;
  constexpr float kCrossbar = 381.0F;
  constexpr float kHalfHeight = 53.0F;
  constexpr float kBorder = 14.0F;
  // From the landing to the finished logo.
  constexpr float kSettleMs = 1950.0F;
  constexpr float kPeeksMs = 4230.0F;

  // One free flight, then the time the eye stays on what it hit.
  struct Flight {
    float start = 0.0F;
    float hit = 0.0F;
    float x0 = 0.0F;
    float x1 = 0.0F;
    float y0 = 0.0F;
    float y1 = 0.0F;
    // Speed at take-off (up is negative) and at the hit.
    float v0 = 0.0F;
    float v1 = 0.0F;
    float hold = 0.0F;
    float deep = 0.0F;
  };

  struct Path {
    // The A and the ring start this late: the peeks come first.
    float lead = 0.0F;
    std::array<Flight, 3> flights{};
    float land = 0.0F;
    float total = 0.0F;
  };

  Path makePath(bool peeks) {
    struct Hop {
      float rise;
      float x;
      float y;
      float hold;
      float deep;
    };
    constexpr std::array<Hop, 3> kHops{{
        {0.0F, -196.0F, kGround, 85.0F, 0.26F},
        {285.0F, 62.0F, kGround, 190.0F, 0.3F},
        {478.0F, 256.0F, kCrossbar, 0.0F, 0.0F},
    }};
    Path path;
    path.lead = peeks ? kPeeksMs : 0.0F;
    float t = path.lead + (peeks ? 1100.0F : 620.0F);
    float x = -430.0F;
    float y = -400.0F;
    for (std::size_t i = 0; i < kHops.size(); ++i) {
      const Hop& hop = kHops[i];
      const float up = std::sqrt(2.0F * hop.rise / kGravity);
      const float down = std::sqrt(2.0F * (hop.y - (y - hop.rise)) / kGravity);
      path.flights[i] = {
          .start = t,
          .hit = t + (up + down) * 1000.0F,
          .x0 = x,
          .x1 = hop.x,
          .y0 = y,
          .y1 = hop.y,
          .v0 = -kGravity * up,
          .v1 = kGravity * down,
          .hold = hop.hold,
          .deep = hop.deep,
      };
      t = path.flights[i].hit + hop.hold;
      x = hop.x;
      y = hop.y;
    }
    path.land = path.flights.back().hit;
    path.total = path.land + kSettleMs;
    return path;
  }

  const Path& pathFor(bool peeks) {
    static const Path kHop = makePath(false);
    static const Path kPeek = makePath(true);
    return peeks ? kPeek : kHop;
  }

  float unit(float v) { return std::clamp(v, 0.0F, 1.0F); }
  float mix(float a, float b, float p) { return a + (b - a) * p; }
  float progress(float t, float from, float to) { return unit((t - from) / (to - from)); }
  float smooth(float p) { return p * p * (3.0F - 2.0F * p); }
  float ease(float t, float from, float to) { return smooth(progress(t, from, to)); }
  float outCubic(float p) { return 1.0F - std::pow(1.0F - p, 3.0F); }
  float inOutCubic(float p) { return p < 0.5F ? 4.0F * p * p * p : 1.0F - std::pow(2.0F - 2.0F * p, 3.0F) * 0.5F; }
  // A dying swing that starts at 0: seconds since the hit, decay, swings per second.
  float swing(float s, float decay, float rate) {
    return s <= 0.0F ? 0.0F : std::exp(-decay * s) * std::sin(2.0F * kPi * rate * s);
  }
  // A light that comes up fast and dies away.
  float flare(float s, float decay, float attack) {
    return s <= 0.0F ? 0.0F : std::exp(-decay * s) * (1.0F - std::exp(-attack * s));
  }
  float speedStretch(float speed) { return 1.0F + 0.2F * std::pow(unit(std::abs(speed) / 3000.0F), 1.4F); }
  // Fast up or down, the pupils lead.
  float lookFor(float speed) { return 9.0F * std::clamp(speed / 2200.0F, -1.0F, 1.0F); }

  void addSpecks(LogoFrame& frame, const Flight& flight, int index, float s, bool onA) {
    // Park-Miller, seeded per touch: the same dust every time.
    std::int64_t seed = static_cast<std::int64_t>(index) * 97 + 5;
    const auto random = [&seed] {
      seed = (seed * 16807) % 2147483647;
      return static_cast<float>(static_cast<double>(seed) / 2147483647.0);
    };
    for (int i = 0; i < 4; ++i) {
      (void)random();
    }
    const int count = onA ? 16 : 11;
    for (int i = 0; i < count; ++i) {
      const float side = i % 2 != 0 ? 1.0F : -1.0F;
      const float out = 160.0F + 420.0F * random();
      const float up = 120.0F + 420.0F * random();
      const float life = 0.35F + 0.4F * random();
      const float r = 1.6F + 2.6F * random();
      const float age = s / life;
      if (age >= 1.0F || frame.speckCount >= LogoFrame::kMaxSpecks) {
        continue;
      }
      frame.specks[static_cast<std::size_t>(frame.speckCount++)] = {
          .x = flight.x1 + side * (104.0F + out * s * (1.0F - 0.4F * age)),
          .y = flight.y1 - up * s + 900.0F * s * s,
          .r = r,
          .alpha = std::pow(1.0F - age, 1.5F),
      };
    }
  }

  // Sets the eye's place and shape for one moment of the flight; returns how much it is stretched.
  void placeEye(LogoFrame& f, const Path& path, float t) {
    const auto it = std::ranges::find_if(path.flights, [t](const Flight& k) { return t < k.hit + k.hold; });
    f.open = 1.0F;
    f.lookX = 11.0F;
    float stretch = 1.0F;
    float bottom = kCrossbar;
    if (it != path.flights.end() && t <= it->hit) {
      const bool first = it == path.flights.begin();
      const float s = std::max(0.0F, t - it->start) / 1000.0F;
      const float d = (it->hit - it->start) / 1000.0F;
      const float v = it->v0 + kGravity * s;
      f.eyeX = mix(it->x0, it->x1, unit(s / d));
      bottom = it->y0 + it->v0 * s + kGravity * s * s * 0.5F;
      // It leans into the flight, and is level again when it touches.
      const float clear = std::min(first ? 1.0F : progress(s, 0.0F, 0.1F), progress(d - s, 0.0F, 0.1F));
      stretch = first && s < 0.05F ? 1.0F : speedStretch(v);
      f.eyeTurn = 11.0F * std::clamp(v / 2200.0F, -1.0F, 1.0F) * smooth(clear);
      f.lookY = lookFor(v);
    } else if (it != path.flights.end()) {
      const float p = (t - it->hit) / it->hold;
      const Flight& next = *std::next(it);
      f.eyeX = it->x1;
      bottom = it->y1;
      // Squashes fast, then pushes off.
      constexpr float kLow = 0.42F;
      const float low = 1.0F - it->deep;
      stretch = p < kLow ? mix(speedStretch(it->v1), low, outCubic(p / kLow))
                         : mix(low, speedStretch(next.v0), std::pow((p - kLow) / (1.0F - kLow), 2.4F));
      f.lid = mix(1.0F, 0.5F, std::sin(kPi * p));
      f.lookY = mix(lookFor(it->v1), lookFor(next.v0), smooth(p));
      f.eyeTurn = it->hold > 120.0F ? -5.0F * std::sin(kPi * p) : 0.0F;
    } else {
      // On the A: it gives, then holds.
      const float s = (t - path.land) / 1000.0F;
      f.eyeX = 256.0F;
      bottom += 27.0F * swing(s, 6.2F, 2.5F);
      const float wobble = 1.0F - 0.25F * std::exp(-7.0F * s) * std::cos(2.0F * kPi * 2.5F * std::max(0.0F, s - 0.04F));
      stretch = mix(speedStretch(path.flights.back().v1), wobble, outCubic(progress(s, 0.0F, 0.045F)));
      f.eyeTurn = 2.6F * swing(s, 5.0F, 2.1F);
    }
    const float half = kHalfHeight * stretch;
    f.eyeH = 2.0F * half - kBorder;
    f.eyeW = 226.0F / std::pow(stretch, 0.8F) - kBorder;
    f.eyeY = bottom - half;
  }

} // namespace

float logoDurationMs(bool peeks) noexcept { return pathFor(peeks).total; }

float logoGreetingMs(bool peeks) noexcept { return pathFor(peeks).lead + 500.0F; }

LogoFrame logoFrameAt(bool peeks, float ms) noexcept {
  const Path& path = pathFor(peeks);
  LogoFrame f;
  if (ms >= path.total) {
    return f;
  }
  f.final = ease(ms, path.total - 280.0F, path.total);
  f.lid = 1.0F;
  // Seconds since the landing.
  const float tau = (ms - path.land) / 1000.0F;

  // The A draws itself, and lights up.
  const float b = ms - path.lead;
  f.base = ease(b, 0.0F, 320.0F);
  f.baseScale = mix(0.9F, 1.0F, outCubic(progress(b, 0.0F, 460.0F)));
  f.draw = inOutCubic(progress(b, 160.0F, 900.0F));
  f.glow = ease(b, 560.0F, 1100.0F);
  f.core = ease(b, 420.0F, 1100.0F);

  f.eyeAlpha = ease(ms, path.flights[0].start, path.flights[0].start + 90.0F);
  placeEye(f, path, ms);

  // Each touch: the A gives under the last one; a push off the ground only nudges it.
  std::size_t ripple = 0;
  for (std::size_t i = 0; i < path.flights.size(); ++i) {
    const Flight& flight = path.flights[i];
    const float s = (ms - flight.hit) / 1000.0F;
    if (s <= 0.0F) {
      break;
    }
    const bool onA = i + 1 == path.flights.size();
    const float weight = onA ? 1.0F : 0.16F;
    const float give = swing(s, 5.6F, 2.5F);
    f.dip += weight * 17.0F * give;
    f.splay += weight * 7.0F * give;
    f.baseY += weight * 9.0F * swing(s, 6.0F, 1.9F);
    f.tilt += weight * 9.0F * swing(s, 2.8F, 1.45F);
    f.squish += weight * 0.1F * swing(s, 3.0F, 1.7F);
    if (onA) {
      f.kick = flare(s, 3.2F, 22.0F);
      f.burst = flare(s, 3.0F, 40.0F);
      f.flash = flare(s, 7.0F, 60.0F);
    }
    constexpr float kRippleS = 0.75F;
    if (s < kRippleS) {
      const float p = s / kRippleS;
      f.ripples[ripple++ % f.ripples.size()] = {
          .x = flight.x1,
          .y = flight.y1 + (onA ? 4.0F : 2.0F),
          .w = onA ? 1.15F * mix(70.0F, 150.0F, outCubic(p)) : mix(70.0F, 190.0F, outCubic(p)),
          .line = mix(7.0F, 1.5F, p),
          .alpha = (1.0F - p) * (1.0F - p) * (onA ? 0.5F : 0.8F),
      };
      addSpecks(f, flight, static_cast<int>(i), s, onA);
    }
  }

  // The ring gathers while the eye travels; the landing sets it spinning, and it slows into its resting place.
  constexpr float kTurn = 0.85F * 2.0F * kPi;
  f.form = mix(0.3F, 1.0F, outCubic(progress(b, 380.0F, 1500.0F)));
  if (tau > 0.0F) {
    f.ring = mix(0.5F, 1.0F, outCubic(progress(tau, 0.0F, 0.22F)));
    f.spin = kTurn * std::pow(1.0F - progress(tau, 0.0F, (kSettleMs - 260.0F) / 1000.0F), 2.7F);
    // A light runs round it.
    const float c = progress(tau, 0.02F, 1.42F);
    f.comet = kPi * 0.5F - (1.0F - std::pow(1.0F - c, 1.6F)) * kPi * 2.7F;
    f.cometAlpha = c < 1.0F ? ease(c, 0.0F, 0.06F) * (1.0F - ease(c, 0.5F, 0.95F)) : 0.0F;
    // The pupils: tight on impact, open, follow the light, then close into the logo's own smile.
    const float follow = ease(tau, 0.2F, 0.42F) * (1.0F - ease(tau, 0.95F, 1.2F));
    f.lid = mix(0.36F, 1.0F, ease(tau, 0.13F, 0.32F)) * (1.0F - ease(tau, 1.0F, 1.16F));
    f.lookX = mix(11.0F, 15.0F * std::cos(f.comet), ease(tau, 0.05F, 0.4F)) * (tau < 0.4F ? 1.0F : follow);
    f.lookY = 7.0F * std::sin(f.comet) * follow + lookFor(path.flights.back().v1) * (1.0F - ease(tau, 0.0F, 0.16F));
    f.open = 1.0F - ease(tau, 1.15F, 1.42F);
    f.sheen = progress(tau, 0.1F, 0.75F);
  } else {
    f.ring = 0.5F * ease(b, 420.0F, 1300.0F);
    f.spin = kTurn - tau * 0.55F;
    f.comet = kPi * 0.5F;
    f.shadow = 1.0F - ease(ms, path.land - 260.0F, path.land);
  }
  return f;
}

std::optional<LogoPeek> logoPeekAt(bool peeks, float ms) noexcept {
  if (!peeks) {
    return std::nullopt;
  }
  const auto blink = [&](float at) { return 1.0F - 0.85F * smooth(std::max(0.0F, 1.0F - std::abs(ms - at) / 120.0F)); };
  const auto inset = [](float in) { return mix(-78.0F, 32.0F, in); };
  // Bottom: up in one go, a look each way, a blink, and down.
  if (ms > 250.0F && ms < 2890.0F) {
    return LogoPeek{
        .top = false,
        .inset = inset(ease(ms, 250.0F, 850.0F) - ease(ms, 2450.0F, 2890.0F)),
        .lid = blink(2150.0F),
        .lookX = 13.0F * ease(ms, 1020.0F, 1230.0F)
            - 26.0F * ease(ms, 1620.0F, 1830.0F)
            + 26.0F * ease(ms, 2150.0F, 2330.0F),
        .lookY = -4.0F + 8.0F * ease(ms, 2400.0F, 2600.0F),
    };
  }
  // Top: down, a look, a blink; its pupils widen as the A starts to draw, and it goes back up to drop in.
  if (ms > 3040.0F && ms < 5310.0F) {
    return LogoPeek{
        .top = true,
        .inset = inset(ease(ms, 3040.0F, 3640.0F) - ease(ms, 4870.0F, 5310.0F)),
        .lid = blink(4210.0F) + 0.22F * ease(ms, 4550.0F, 4690.0F),
        .lookX = -11.0F + 24.0F * ease(ms, 3810.0F, 4020.0F),
        .lookY = 5.0F - 8.0F * ease(ms, 4870.0F, 5090.0F),
    };
  }
  return std::nullopt;
}

LogoFrame logoHurried(const LogoFrame& from, float ms) noexcept {
  const LogoFrame rest;
  if (ms >= kLogoHurryMs) {
    return rest;
  }
  const float p = unit(ms / kLogoHurryMs);
  const float e = 1.0F - std::pow(1.0F - p, 5.0F);
  LogoFrame f = from;
  for (float LogoFrame::* const field :
       {&LogoFrame::base,      &LogoFrame::baseScale, &LogoFrame::baseY, &LogoFrame::draw,    &LogoFrame::glow,
        &LogoFrame::core,      &LogoFrame::flash,     &LogoFrame::dip,   &LogoFrame::splay,   &LogoFrame::eyeX,
        &LogoFrame::eyeY,      &LogoFrame::eyeW,      &LogoFrame::eyeH,  &LogoFrame::eyeTurn, &LogoFrame::eyeAlpha,
        &LogoFrame::shadow,    &LogoFrame::open,      &LogoFrame::lookX, &LogoFrame::lookY,   &LogoFrame::form,
        &LogoFrame::tilt,      &LogoFrame::squish,    &LogoFrame::ring,  &LogoFrame::burst,   &LogoFrame::kick,
        &LogoFrame::cometAlpha}) {
    f.*field = mix(from.*field, rest.*field, e);
  }
  f.lid = f.open < 1.0F ? 0.0F : from.lid;
  // The parts are home before the finished picture covers them, so nothing shows twice.
  f.final = std::max(from.final, ease(p, 0.62F, 1.0F));
  for (LogoRipple& ripple : f.ripples) {
    ripple.alpha *= 1.0F - p;
  }
  f.speckCount = 0;
  return f;
}

LogoPeek logoPeekHurried(const LogoPeek& from, float ms) noexcept {
  LogoPeek peek = from;
  peek.inset -= 165.0F * unit(ms / 160.0F);
  return peek;
}
