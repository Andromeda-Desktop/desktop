#include "render/live/live_scene.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace live {

  namespace {

    // The y of a cubic Bezier easing at x (CSS cubic-bezier).
    float ease(const std::array<float, 4>& s, float x) {
      const auto at = [](float a, float b, float t) {
        return ((1.0F - 3.0F * b + 3.0F * a) * t + (3.0F * b - 6.0F * a)) * t * t + 3.0F * a * t;
      };
      float low = 0.0F;
      float high = 1.0F;
      float t = x;
      for (int i = 0; i < 16; ++i) {
        (at(s[0], s[2], t) < x ? low : high) = t;
        t = (low + high) / 2.0F;
      }
      return at(s[1], s[3], t);
    }

    Vec2 distance(const Mat3& a, const Mat3& b, float x, float y) {
      const Vec2 p = a.transformPoint(x, y);
      const Vec2 q = b.transformPoint(x, y);
      return {.x = q.x - p.x, .y = q.y - p.y};
    }

    DamageRect boundsOf(const Mat3& m, const DamageRect& r) {
      DamageRect out{.x0 = 1e9F, .y0 = 1e9F, .x1 = -1e9F, .y1 = -1e9F};
      for (const float x : {r.x0, r.x1}) {
        for (const float y : {r.y0, r.y1}) {
          const Vec2 p = m.transformPoint(x, y);
          out.x0 = std::min(out.x0, p.x);
          out.y0 = std::min(out.y0, p.y);
          out.x1 = std::max(out.x1, p.x);
          out.y1 = std::max(out.y1, p.y);
        }
      }
      return out;
    }

  } // namespace

  std::optional<std::array<float, 3>> Motion::at(double seconds) const {
    if (seconds < begin || values.empty() || duration <= 0.0) {
      return std::nullopt;
    }
    const double phase = std::fmod(seconds - begin, duration) / duration;
    std::size_t i = 0;
    while (i + 1 < times.size() && times[i + 1] <= phase) {
      ++i;
    }
    if (discrete || i + 1 >= values.size()) {
      return values[std::min(i, values.size() - 1)];
    }
    const double span = times[i + 1] - times[i];
    float t = span > 0.0 ? static_cast<float>((phase - times[i]) / span) : 1.0F;
    if (i < splines.size()) {
      t = ease(splines[i], t);
    }
    std::array<float, 3> out{};
    for (std::size_t k = 0; k < out.size(); ++k) {
      out[k] = values[i][k] + (values[i + 1][k] - values[i][k]) * t;
    }
    return out;
  }

  Mat3 Motion::matrix(Kind kind, const std::array<float, 3>& v) {
    switch (kind) {
    case Kind::Translate:
      return Mat3::translation(v[0], v[1]);
    case Kind::Rotate:
      return Mat3::translation(v[1], v[2]) * Mat3::rotation(v[0] * std::numbers::pi_v<float> / 180.0F)
          * Mat3::translation(-v[1], -v[2]);
    case Kind::Scale:
      return Mat3::scale(v[0], v[1]);
    case Kind::Opacity:
      break;
    }
    return Mat3::identity();
  }

  Mat3 Step::at(double seconds) const {
    Mat3 out = placed;
    bool running = false;
    for (const Motion& motion : motions) {
      if (const auto value = motion.at(seconds); value.has_value()) {
        out = out * Motion::matrix(motion.kind, *value);
        running = true;
      }
    }
    return running ? out : rest;
  }

  bool Part::moves() const noexcept {
    return !fades.empty() || std::ranges::any_of(steps, [](const auto& step) { return !step->motions.empty(); });
  }

  Mat3 Part::transform(double seconds) const {
    Mat3 out = Mat3::identity();
    for (const auto& step : steps) {
      out = out * step->at(seconds);
    }
    return out;
  }

  float Part::alpha(double seconds) const {
    float out = opacity;
    for (const Motion& fade : fades) {
      if (const auto value = fade.at(seconds); value.has_value()) {
        out = (*value)[0];
      }
    }
    return std::clamp(out, 0.0F, 1.0F);
  }

  float Scene::speed(double seconds, const DamageRect& visible, float pixel) const {
    constexpr double kStep = 1.0 / 30.0;
    constexpr int kProbes = 4;
    float fastest = 0.0F;
    for (const Part& part : parts) {
      if (!part.moves()) {
        continue;
      }
      if (!part.fades.empty()) {
        // A fade is smooth with a new shade every other 255th.
        fastest = std::max(fastest, std::abs(part.alpha(seconds + kStep) - part.alpha(seconds)) * 127.0F);
      }
      const Mat3 now = part.transform(seconds);
      const Mat3 next = part.transform(seconds + kStep);
      if (now.m == next.m) {
        continue;
      }
      // Points of the screen the part covers now, followed for a moment.
      const DamageRect box = boundsOf(now, part.bounds);
      const DamageRect seen{
          .x0 = std::max(box.x0, visible.x0), .y0 = std::max(box.y0, visible.y0),
          .x1 = std::min(box.x1, visible.x1), .y1 = std::min(box.y1, visible.y1)};
      if (seen.empty()) {
        continue;
      }
      const Mat3 back = now.inverse();
      for (int i = 0; i <= kProbes; ++i) {
        for (int j = 0; j <= kProbes; ++j) {
          const Vec2 local = back.transformPoint(
              seen.x0 + (seen.x1 - seen.x0) * static_cast<float>(i) / kProbes,
              seen.y0 + (seen.y1 - seen.y0) * static_cast<float>(j) / kProbes
          );
          const Vec2 d = distance(now, next, local.x, local.y);
          fastest = std::max(fastest, std::hypot(d.x, d.y) / std::max(pixel, 1e-6F));
        }
      }
    }
    return fastest / static_cast<float>(kStep);
  }

  std::optional<DamageRect> Scene::movingBounds(double seconds) const {
    std::optional<DamageRect> out;
    for (const Part& part : parts) {
      if (!part.moves()) {
        continue;
      }
      const DamageRect box = boundsOf(part.transform(seconds), part.bounds);
      out = out.has_value() ? uniteRects(*out, box) : box;
    }
    return out;
  }

  std::size_t Scene::bytes() const noexcept {
    std::size_t out = 0;
    for (const Part& part : parts) {
      out += part.pixels.size() + part.lines.size() * sizeof(Vertex);
    }
    return out;
  }

  std::array<float, 2> stretch(const Mat3& m) noexcept {
    // The singular values of the 2 x 2 part.
    const float a = m.m[0];
    const float b = m.m[1];
    const float c = m.m[3];
    const float d = m.m[4];
    const float sum = (a * a + b * b + c * c + d * d) / 2.0F;
    const float det = a * d - b * c;
    const float root = std::sqrt(std::max(sum * sum - det * det, 0.0F));
    return {std::sqrt(sum + root), std::sqrt(std::max(sum - root, 0.0F))};
  }

} // namespace live
