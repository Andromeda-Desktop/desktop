#include "render/live/wind.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace live {

  namespace {

    constexpr double kMean = 0.16;   // what blows in a calm
    constexpr double kWarmUp = 8.0;  // s until the wood swings as if it always had
    constexpr double kCarry = 0.022; // screens a second in a calm

    double fraction(double x) noexcept { return x - std::floor(x); }

    // Some 25,000 a frame: whole numbers mixed, no sine.
    double grid(std::uint32_t x, std::uint32_t y) noexcept {
      std::uint32_t n = x * 0x9E3779B1U ^ y * 0x85EBCA77U;
      n = (n ^ n >> 15) * 0x2C1B3C6DU;
      n = (n ^ n >> 12) * 0x297A2D39U;
      return static_cast<double>(n ^ n >> 15) * 0x1p-32;
    }

    double puffs(double t) noexcept {
      const double spell = std::min(std::pow(noise(t * 0.115), 2.2) * 1.7, 1.25);
      return spell * (0.25 + 1.15 * noise(t * 0.62 + 11.0) + 0.35 * (noise(t * 1.7 + 70.0) - 0.5))
          + 0.16 * noise(t * 0.31 + 40.0);
    }

    // A spring that follows `to` with `rate` radians a second.
    void follow(double& at, double& speed, double to, double rate, double damping) noexcept {
      speed += (rate * rate * (to - at) - 2.0 * damping * rate * speed) * Wind::kStep;
      at += speed * Wind::kStep;
    }

  } // namespace

  double chance(double n) noexcept { return fraction(std::sin(n * 127.1 + 3.7) * 43758.5453); }

  double noise(double x) noexcept {
    const double i = std::floor(x);
    double f = x - i;
    f = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    return std::lerp(chance(std::fmod(i, 65536.0)), chance(std::fmod(i + 1.0, 65536.0)), f);
  }

  double noise(double x, double y) noexcept {
    const double i = std::floor(x);
    const double j = std::floor(y);
    double f = x - i;
    double g = y - j;
    f = f * f * (3.0 - 2.0 * f);
    g = g * g * (3.0 - 2.0 * g);
    const auto a = static_cast<std::uint32_t>(static_cast<std::int64_t>(i));
    const auto b = static_cast<std::uint32_t>(static_cast<std::int64_t>(j));
    const double low = grid(a, b) * (1.0 - f) + grid(a + 1U, b) * f;
    const double high = grid(a, b + 1U) * (1.0 - f) + grid(a + 1U, b + 1U) * f;
    return low * (1.0 - g) + high * g;
  }

  Wind::Wind(double seconds) : m_seconds(seconds - kWarmUp) {
    while (m_seconds < seconds) {
      step();
    }
    m_ride = {kCarry * seconds, seconds, seconds};
  }

  void Wind::step() {
    m_seconds += kStep;
    const double blows = puffs(m_seconds) - kMean;
    m_rises = (blows - m_blows) / kStep;
    m_blows = blows;
    follow(m_bend.bough, m_speed.bough, blows, 2.1, 0.24);
    follow(m_bend.twig, m_speed.twig, blows, 5.2, 0.16);
    m_last = (m_last + 1) % kPast;
    m_past[m_last] = m_bend;
    const double push = std::max(blows, -0.2);
    m_pace = {kCarry + (blows > 0.0 ? 0.080 : 0.02) * blows, 1.0 + 1.1 * push, 1.0 + 0.35 * push};
    m_ride.carried += m_pace.carried * kStep;
    m_ride.turned += m_pace.turned * kStep;
    m_ride.fallen += m_pace.fallen * kStep;
  }

  Wind::Bend Wind::bend(double late) const noexcept {
    const double steps = std::clamp(late / kStep, 0.0, static_cast<double>(kPast - 2));
    const auto whole = static_cast<std::size_t>(steps);
    const double part = steps - static_cast<double>(whole);
    const Bend& a = m_past[(m_last + kPast - whole) % kPast];
    const Bend& b = m_past[(m_last + kPast - whole - 1) % kPast];
    return {std::lerp(a.bough, b.bough, part), std::lerp(a.twig, b.twig, part)};
  }

} // namespace live
