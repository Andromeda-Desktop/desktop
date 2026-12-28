#include "ui/files/photo_edit.h"

#include "ui/files/photo_parts.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <numbers>
#include <thread>

namespace photo_edit {

  namespace {
    // Shares of the photo's side: a crop is placed within the first and still counts as fitting within the second, so
    // float rounding never pushes one that touches the edge out.
    constexpr float kPlaced = 2e-5F;
    constexpr float kFits = 1e-4F;

    float radians(float degrees) { return degrees * std::numbers::pi_v<float> / 180.0F; }

    // How far the crop's corner (px, py), in photo pixels from the middle, lies over the edge: 1 = on the edge.
    float reach(float px, float py, float cosine, float sine, float halfW, float halfH) {
      const float x = (px * cosine) + (py * sine);
      const float y = (py * cosine) - (px * sine);
      return std::max(std::abs(x) / halfW, std::abs(y) / halfH);
    }

    struct Frame {
      float left = 0.0F;
      float top = 0.0F;
      float right = 0.0F;
      float bottom = 0.0F;
    };

    Frame frameOf(const Recipe& r, Size turned) {
      const auto w = static_cast<float>(turned.width);
      const auto h = static_cast<float>(turned.height);
      return {.left = (r.cx - (r.cw / 2.0F)) * w, .top = (r.cy - (r.ch / 2.0F)) * h,
              .right = (r.cx + (r.cw / 2.0F)) * w, .bottom = (r.cy + (r.ch / 2.0F)) * h};
    }

    Recipe withFrame(Recipe r, Size turned, const Frame& f) {
      const auto w = static_cast<float>(turned.width);
      const auto h = static_cast<float>(turned.height);
      r.cx = (f.left + f.right) / 2.0F / w;
      r.cy = (f.top + f.bottom) / 2.0F / h;
      r.cw = (f.right - f.left) / w;
      r.ch = (f.bottom - f.top) / h;
      return r;
    }

    bool frameFits(const Frame& f, Size turned, float degrees, float slack) {
      const float cosine = std::cos(radians(degrees));
      const float sine = std::sin(radians(degrees));
      const float halfW = static_cast<float>(turned.width) / 2.0F;
      const float halfH = static_cast<float>(turned.height) / 2.0F;
      const float most = std::max({reach(f.left, f.top, cosine, sine, halfW, halfH), reach(f.right, f.top, cosine, sine, halfW, halfH),
                                   reach(f.left, f.bottom, cosine, sine, halfW, halfH), reach(f.right, f.bottom, cosine, sine, halfW, halfH)});
      return most <= 1.0F + slack;
    }

    Frame between(const Frame& a, const Frame& b, float t) {
      return {.left = std::lerp(a.left, b.left, t), .top = std::lerp(a.top, b.top, t),
              .right = std::lerp(a.right, b.right, t), .bottom = std::lerp(a.bottom, b.bottom, t)};
    }

    // As far from `from`, which fits, to `to` as the photo allows (what fits is convex, so one search finds the edge).
    Frame toward(const Frame& from, const Frame& to, Size turned, float degrees) {
      if (frameFits(to, turned, degrees, kPlaced)) {
        return to;
      }
      float good = 0.0F;
      float bad = 1.0F;
      for (int i = 0; i < 20; ++i) {
        const float t = (good + bad) / 2.0F;
        (frameFits(between(from, to, t), turned, degrees, kPlaced) ? good : bad) = t;
      }
      return between(from, to, good);
    }

    std::uint8_t toByte(float v) { return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F)); }

    // Catmull-Rom weights for the samples at -1, 0, 1, 2 around a point t past sample 0.
    std::array<float, 4> weights(float t) {
      const float t2 = t * t;
      const float t3 = t2 * t;
      return {(-0.5F * t3) + t2 - (0.5F * t), (1.5F * t3) - (2.5F * t2) + 1.0F, (-1.5F * t3) + (2.0F * t2) + (0.5F * t),
              (0.5F * t3) - (0.5F * t2)};
    }

    // Where a pixel of the turned and mirrored photo lies in the photo as stored: at = base + x * dx + y * dy.
    struct Stride {
      std::ptrdiff_t base = 0;
      std::ptrdiff_t dx = 0;
      std::ptrdiff_t dy = 0;
    };

    Stride strideOf(Size photo, const Recipe& r) {
      const std::ptrdiff_t w = photo.width;
      const std::ptrdiff_t h = photo.height;
      Stride s;
      switch (r.turns) {
      case 1: s = {.base = (h - 1) * w, .dx = -w, .dy = 1}; break;
      case 2: s = {.base = (h * w) - 1, .dx = -1, .dy = -w}; break;
      case 3: s = {.base = w - 1, .dx = w, .dy = -1}; break;
      default: s = {.base = 0, .dx = 1, .dy = w}; break;
      }
      if (r.mirror) {
        const std::ptrdiff_t across = turnedSize(photo, r.turns).width;
        s.base += (across - 1) * s.dx;
        s.dx = -s.dx;
      }
      return s;
    }
  } // namespace

  bool Recipe::onlyTurned() const {
    Recipe rest = *this;
    rest.turns = 0;
    rest.mirror = false;
    return rest.untouched();
  }

  Size turnedSize(Size photo, int turns) {
    return (turns & 1) != 0 ? Size{.width = photo.height, .height = photo.width} : photo;
  }

  Size resultSize(Size photo, const Recipe& recipe) {
    const Size t = turnedSize(photo, recipe.turns);
    const auto part = [](float share, int side) {
      return std::clamp(static_cast<int>(std::lround(share * static_cast<float>(side))), 1, std::max(1, side));
    };
    return {.width = part(recipe.cw, t.width), .height = part(recipe.ch, t.height)};
  }

  std::vector<Mark> cleanedMarks(std::vector<Mark> marks) {
    constexpr std::size_t kLongestText = 2000;
    constexpr float kFar = 2.0F; // no photo reaches further from its middle than 0.71
    std::erase_if(marks, [](const Mark& mark) {
      const std::size_t least = mark.kind == Mark::Kind::Arrow || mark.framed() ? 2 : 1;
      return mark.points.size() < least || std::ranges::any_of(mark.points, [](const Point& p) { return !std::isfinite(p.x) || !std::isfinite(p.y); });
    });
    marks.resize(std::min(marks.size(), kMostMarks));
    const auto within = [](float v, float low, float high, float fallback) { return std::isfinite(v) ? std::clamp(v, low, high) : fallback; };
    for (Mark& mark : marks) {
      mark.points.resize(std::min(mark.points.size(), kMostPoints));
      for (std::size_t i = 0; i < mark.points.size(); ++i) {
        const float low = mark.framed() && i == 1 ? 1e-5F : -kFar; // half a size
        mark.points[i] = {.x = std::clamp(mark.points[i].x, low, kFar), .y = std::clamp(mark.points[i].y, low, kFar)};
      }
      if (mark.text.size() > kLongestText) {
        std::size_t end = kLongestText;
        while (end > 0 && (static_cast<unsigned char>(mark.text[end]) & 0xC0) == 0x80) {
          --end; // not in the middle of a letter
        }
        mark.text.resize(end);
      }
      mark.ink &= 0xFFFFFF;
      mark.size = within(mark.size, 5e-4F, 0.5F, 0.005F);
      mark.degrees = within(mark.degrees, -360.0F, 360.0F, 0.0F);
    }
    return marks;
  }

  Recipe worn(Recipe r) {
    std::erase_if(r.parts, [](const Part& part) { return part.grade == Grade{}; });
    return r;
  }

  Recipe cleaned(Recipe r, Size photo) {
    const auto within = [](float v, float low, float high, float fallback) {
      return std::isfinite(v) ? std::clamp(v, low, high) : fallback;
    };
    const auto cleanedGrade = [&within](Grade g) {
      for (const GradeValue& v : kGradeValues) {
        g.*v.at = within(g.*v.at, -1.0F, 1.0F, 0.0F);
      }
      g.look = g.look > 0 && g.look < static_cast<int>(kLooks.size()) ? g.look : 0;
      g.strength = g.look == 0 ? 1.0F : within(g.strength, 0.0F, 1.0F, 1.0F);
      return g;
    };
    r.turns &= 3;
    r.degrees = within(r.degrees, -kMaxDegrees, kMaxDegrees, 0.0F);
    r.grade = cleanedGrade(r.grade);
    const Size mask = photo_parts::maskSize(photo);
    std::erase_if(r.parts, [&mask](const Part& part) {
      return !part.mask || part.mask->width != mask.width || part.mask->height != mask.height ||
          part.mask->cover.size() != static_cast<std::size_t>(mask.width) * static_cast<std::size_t>(mask.height);
    });
    r.parts.resize(std::min(r.parts.size(), kMostParts));
    for (Part& part : r.parts) {
      part.grade = cleanedGrade(part.grade);
    }
    std::erase_if(r.patches, [&photo](const PatchPtr& patch) {
      return !patch || patch->x < 0 || patch->y < 0 || patch->picture.width < 1 || patch->picture.height < 1 || patch->picture.width > photo.width - patch->x ||
          patch->picture.height > photo.height - patch->y ||
          patch->picture.rgba.size() != static_cast<std::size_t>(patch->picture.width) * static_cast<std::size_t>(patch->picture.height) * 4;
    });
    r.patches.resize(std::min(r.patches.size(), kMostPatches));
    r.marks = cleanedMarks(std::move(r.marks));
    r.cw = within(r.cw, 1e-3F, 1.0F, 1.0F);
    r.ch = within(r.ch, 1e-3F, 1.0F, 1.0F);
    r.cx = within(r.cx, -0.5F, 0.5F, 0.0F);
    r.cy = within(r.cy, -0.5F, 0.5F, 0.0F);
    return fitted(r, photo);
  }

  bool cropFits(const Recipe& recipe, Size photo) {
    const Size t = turnedSize(photo, recipe.turns);
    return frameFits(frameOf(recipe, t), t, recipe.degrees, kFits);
  }

  Recipe fitted(Recipe r, Size photo) {
    const Size t = turnedSize(photo, r.turns);
    if (t.width <= 0 || t.height <= 0 || frameFits(frameOf(r, t), t, r.degrees, kFits)) {
      return r;
    }
    const float cosine = std::cos(radians(r.degrees));
    const float sine = std::sin(radians(r.degrees));
    const float halfW = static_cast<float>(t.width) / 2.0F;
    const float halfH = static_cast<float>(t.height) / 2.0F;
    float px = r.cx * static_cast<float>(t.width);
    float py = r.cy * static_cast<float>(t.height);
    // A middle on or over the edge leaves no room for any crop: it comes in first.
    constexpr float kMiddleReach = 0.9F;
    if (const float out = reach(px, py, cosine, sine, halfW, halfH); out > kMiddleReach) {
      px *= kMiddleReach / out;
      py *= kMiddleReach / out;
      r.cx = px / static_cast<float>(t.width);
      r.cy = py / static_cast<float>(t.height);
    }
    const Frame middle{.left = px, .top = py, .right = px, .bottom = py};
    return withFrame(r, t, toward(middle, frameOf(r, t), t, r.degrees));
  }

  Recipe turnedClockwise(Recipe r) {
    r.turns = (r.turns + (r.mirror ? 3 : 1)) & 3;
    const float cx = r.cx;
    r.cx = r.cy == 0.0F ? 0.0F : -r.cy;
    r.cy = cx;
    std::swap(r.cw, r.ch);
    for (Mark& mark : r.marks) {
      for (std::size_t i = 0; i < mark.points.size(); ++i) {
        Point& p = mark.points[i];
        p = mark.framed() && i == 1 ? Point{.x = p.y, .y = p.x} : Point{.x = -p.y, .y = p.x};
      }
    }
    return r;
  }

  Recipe mirrored(Recipe r) {
    r.mirror = !r.mirror;
    r.degrees = r.degrees == 0.0F ? 0.0F : -r.degrees;
    r.cx = r.cx == 0.0F ? 0.0F : -r.cx;
    for (Mark& mark : r.marks) {
      mark.degrees = -mark.degrees;
      for (std::size_t i = 0; i < mark.points.size(); ++i) {
        mark.points[i].x *= mark.framed() && i == 1 ? 1.0F : -1.0F;
      }
    }
    return r;
  }

  Recipe dragged(const Recipe& from, Size photo, Grip grip, float dx, float dy, float ratio, float minimum) {
    const Size t = turnedSize(photo, from.turns);
    const Frame start = frameOf(from, t);
    if (grip.x == 0 && grip.y == 0) {
      // The whole crop: across first, then down, so it slides along an edge it meets.
      const Frame across = toward(start, {start.left + dx, start.top, start.right + dx, start.bottom}, t, from.degrees);
      return withFrame(from, t, toward(across, {across.left, across.top + dy, across.right, across.bottom + dy}, t, from.degrees));
    }
    const float least = std::min({minimum, start.right - start.left, start.bottom - start.top});
    if (ratio <= 0.0F) {
      Frame wide = start;
      if (grip.x < 0) {
        wide.left = std::min(start.left + dx, start.right - least);
      } else if (grip.x > 0) {
        wide.right = std::max(start.right + dx, start.left + least);
      }
      const Frame across = toward(start, wide, t, from.degrees);
      Frame tall = across;
      if (grip.y < 0) {
        tall.top = std::min(start.top + dy, start.bottom - least);
      } else if (grip.y > 0) {
        tall.bottom = std::max(start.bottom + dy, start.top + least);
      }
      return withFrame(from, t, toward(across, tall, t, from.degrees));
    }
    // A kept shape: the side or corner across from the grip stays, and the longer of the two pulls sets the size.
    const float w = start.right - start.left;
    const float h = start.bottom - start.top;
    const float pullW = grip.x != 0 ? w + (dx * static_cast<float>(grip.x)) : 0.0F;
    const float pullH = grip.y != 0 ? h + (dy * static_cast<float>(grip.y)) : 0.0F;
    const float leastW = std::max(least, least * ratio);
    const float newW = std::max({leastW, pullW, pullH * ratio});
    const float newH = newW / ratio;
    const auto span = [](float low, float high, float size, int side) {
      if (side < 0) {
        return std::pair{high - size, high};
      }
      if (side > 0) {
        return std::pair{low, low + size};
      }
      const float middle = (low + high) / 2.0F;
      return std::pair{middle - (size / 2.0F), middle + (size / 2.0F)};
    };
    const auto [left, right] = span(start.left, start.right, newW, grip.x);
    const auto [top, bottom] = span(start.top, start.bottom, newH, grip.y);
    return withFrame(from, t, toward(start, {left, top, right, bottom}, t, from.degrees));
  }

  Recipe shaped(const Recipe& recipe, Size photo, float ratio) {
    const Size t = turnedSize(photo, recipe.turns);
    if (ratio <= 0.0F || t.width <= 0 || t.height <= 0) {
      return recipe;
    }
    const Frame f = frameOf(recipe, t);
    // The new shape covers the present crop, then shrinks until it fits the photo.
    const float w = std::max(f.right - f.left, (f.bottom - f.top) * ratio);
    const float h = w / ratio;
    const float mx = (f.left + f.right) / 2.0F;
    const float my = (f.top + f.bottom) / 2.0F;
    Recipe out = withFrame(recipe, t, {mx - (w / 2.0F), my - (h / 2.0F), mx + (w / 2.0F), my + (h / 2.0F)});
    return fitted(out, photo);
  }

  namespace {
    // The light of one channel as a function, and how far each colour goes from its grey.
    struct Curve {
      std::array<float, 3> power{};
      Grade g;
      float fade = 0.0F;

      explicit Curve(const Grade& people) {
        // The look under people's own values. Colour is a share of a share, so a black and white look stays that.
        const Look& look = kLooks[static_cast<std::size_t>(people.look)];
        const float strength = people.strength;
        g = people;
        for (const GradeValue& v : kGradeValues) {
          g.*v.at = v.at == &Grade::color ? ((1.0F + (people.*v.at)) * (1.0F + (look.grade.*v.at * strength))) - 1.0F
                                          : std::clamp((people.*v.at) + (look.grade.*v.at * strength), -1.0F, 1.0F);
        }
        fade = look.fade * strength;
        // Brightness bends the middle of the range; warmth moves red and blue against each other, tint green against both.
        const float middle = std::exp2(-1.1F * g.brightness);
        power = {middle * (1.0F - (0.25F * g.warmth) - (0.06F * g.tint)), middle * (1.0F - (0.03F * g.warmth) + (0.16F * g.tint)),
                 middle * (1.0F + (0.3F * g.warmth) - (0.06F * g.tint))};
      }
      // Shadows and highlights each pull their own end of the range. Towards the middle they go further than away from it:
      // that way darker stays darker.
      static float pulled(float v, float by) {
        const float rest = 1.0F - v;
        return v + ((by > 0.0F ? 2.2F : 1.0F) * by * v * rest * rest * rest);
      }
      // Contrast bends the two halves apart or flattens them.
      [[nodiscard]] float contrasted(float v) const {
        if (g.contrast > 0.0F) {
          const float bend = 4.0F * g.contrast;
          return (std::tanh(bend * (v - 0.5F)) / std::tanh(bend / 2.0F) + 1.0F) / 2.0F;
        }
        return 0.5F + ((v - 0.5F) * (1.0F + (0.5F * g.contrast)));
      }
      [[nodiscard]] float at(std::size_t channel, float v) const {
        v = power[channel] == 1.0F ? v : std::pow(v, power[channel]);
        v = pulled(v, g.shadows);
        v = 1.0F - pulled(1.0F - v, -g.highlights);
        v = g.contrast == 0.0F ? v : contrasted(v);
        return fade + (v * (1.0F - fade));
      }
    };
  } // namespace

  Light light(const Grade& people) {
    const Curve curve(people);
    Light out;
    out.color = 1.0F + curve.g.color;
    for (std::size_t c = 0; c < out.table.size(); ++c) {
      for (std::size_t i = 0; i < 256; ++i) {
        const float v = curve.at(c, static_cast<float>(i) / 255.0F);
        out.exact[c][i] = v * 255.0F;
        out.table[c][i] = toByte(v);
      }
    }
    return out;
  }

  namespace {
    constexpr std::size_t kFine = 4096;
  }
  FineLight::FineLight(const Grade& grade) {
    const Curve curve(grade);
    m_color = 1.0F + curve.g.color;
    for (std::size_t c = 0; c < m_table.size(); ++c) {
      m_table[c].resize(kFine + 1);
      for (std::size_t i = 0; i <= kFine; ++i) {
        m_table[c][i] = curve.at(c, static_cast<float>(i) / static_cast<float>(kFine));
      }
    }
  }
  std::array<float, 3> FineLight::operator()(const std::array<float, 3>& colour) const {
    std::array<float, 3> v{};
    for (std::size_t c = 0; c < v.size(); ++c) {
      v[c] = m_table[c][static_cast<std::size_t>((std::clamp(colour[c], 0.0F, 1.0F) * static_cast<float>(kFine)) + 0.5F)];
    }
    const float grey = (0.299F * v[0]) + (0.587F * v[1]) + (0.114F * v[2]);
    for (float& c : v) {
      c = std::clamp(grey + ((c - grey) * m_color), 0.0F, 1.0F);
    }
    return v;
  }

  void applyLight(const std::uint8_t* in, std::uint8_t* out, std::size_t pixels, const Light& light) {
    if (light.color == 1.0F) {
      for (std::size_t i = 0; i < pixels; ++i, in += 4, out += 4) {
        out[0] = light.table[0][in[0]];
        out[1] = light.table[1][in[1]];
        out[2] = light.table[2][in[2]];
        out[3] = in[3];
      }
      return;
    }
    const auto byte = [](float v) { return static_cast<std::uint8_t>(std::clamp(v + 0.5F, 0.0F, 255.0F)); };
    for (std::size_t i = 0; i < pixels; ++i, in += 4, out += 4) {
      const float r = light.exact[0][in[0]];
      const float g = light.exact[1][in[1]];
      const float b = light.exact[2][in[2]];
      const float grey = (0.299F * r) + (0.587F * g) + (0.114F * b);
      out[0] = byte(grey + ((r - grey) * light.color));
      out[1] = byte(grey + ((g - grey) * light.color));
      out[2] = byte(grey + ((b - grey) * light.color));
      out[3] = in[3];
    }
  }

  std::size_t pixelAt(Size photo, const Recipe& recipe, int x, int y) {
    const Stride s = strideOf(photo, recipe);
    return static_cast<std::size_t>(s.base + (x * s.dx) + (y * s.dy));
  }

  namespace {
    // The scale of Beyond: 0 to 4.
    const std::array<float, 256>& farValues() {
      static const auto values = [] {
        std::array<float, 256> out{};
        for (std::size_t i = 0; i < out.size(); ++i) {
          out[i] = (std::exp2(static_cast<float>(i) / 255.0F * 8.005625F) - 1.0F) / 64.0F;
        }
        return out;
      }();
      return values;
    }
    float eased(float from, float to, float v) {
      const float t = std::clamp((v - from) / (to - from), 0.0F, 1.0F);
      return t * t * (3.0F - (2.0F * t));
    }
    // The photo's colour, from the second picture where the first has lost it, with `back` of what is past white brought
    // under it. photo_shader.cpp has the same.
    std::array<float, 3> reached(const std::uint8_t* shown, const std::uint8_t* beyond, float top, float back) {
      std::array<float, 3> v{};
      const float says = static_cast<float>(beyond[3]) / 255.0F;
      for (std::size_t c = 0; c < v.size(); ++c) {
        v[c] = static_cast<float>(shown[c]) / 255.0F;
        const float lost = std::max(1.0F - eased(0.06F, 0.2F, v[c]), eased(0.94F, 1.0F, v[c])) * says;
        v[c] += (farValues()[beyond[c]] - v[c]) * lost;
      }
      constexpr float kKnee = 0.55F;
      const float most = std::max({v[0], v[1], v[2]});
      if (most > kKnee && back > 0.0F) {
        const float room = (top - 1.0F) * back / (1.0F - kKnee);
        const float at = std::min((most - kKnee) / (1.0F - kKnee) / (1.0F + room), 1.0F);
        const float by = (kKnee + ((1.0F - kKnee) * at * (1.0F + room) / (1.0F + (room * at)))) / most;
        // Together, so a colour stays that colour; without any light on it the photo is what it was.
        const float share = std::min(back * 5.0F, 1.0F);
        for (float& c : v) {
          c = std::lerp(std::min(c, 1.0F), std::min(c * by, 1.0F), share);
        }
      }
      for (float& c : v) {
        c = std::min(c, 1.0F);
      }
      return v;
    }
  } // namespace

  float topOf(const std::uint8_t* beyond, Size size) {
    const std::size_t pixels = static_cast<std::size_t>(std::max(0, size.width)) * static_cast<std::size_t>(std::max(0, size.height));
    std::array<std::size_t, 256> counts{};
    std::size_t all = 0;
    for (std::size_t i = 0; i < pixels; i += std::max<std::size_t>(1, pixels / 200000)) {
      const std::uint8_t* p = beyond + (i * 4);
      ++counts[std::max({p[0], p[1], p[2]})];
      ++all;
    }
    std::size_t above = 0;
    std::size_t at = 255;
    while (at > 0 && (above += counts[at]) * 1000 <= all) {
      --at;
    }
    return std::clamp(farValues()[at], 1.0F, 3.0F);
  }

  float recovered(const Grade& grade) {
    const Curve curve(grade);
    return std::clamp(std::max(0.0F, -curve.g.highlights) + (0.7F * std::max(0.0F, -curve.g.brightness)), 0.0F, 1.0F);
  }

  Recipe automatic(Recipe recipe, const std::uint8_t* rgba, Size size, Beyond beyond) {
    std::array<std::uint32_t, 256> counts{};
    const std::size_t pixels = static_cast<std::size_t>(std::max(0, size.width)) * static_cast<std::size_t>(std::max(0, size.height));
    const std::size_t step = std::max<std::size_t>(1, pixels / 65536);
    std::uint32_t total = 0;
    std::uint32_t lost = 0;
    for (std::size_t i = 0; i < pixels; i += step) {
      const std::uint8_t* p = rgba + (i * 4);
      if (p[3] < 16) {
        continue; // clear parts say nothing about the light
      }
      if (beyond) {
        const std::uint8_t* far = beyond.rgba + (i * 4);
        lost += std::max({farValues()[far[0]], farValues()[far[1]], farValues()[far[2]]}) > 1.05F ? 1 : 0;
      }
      ++counts[static_cast<std::size_t>(((p[0] * 54) + (p[1] * 183) + (p[2] * 19)) >> 8)];
      ++total;
    }
    if (total == 0) {
      return recipe;
    }
    const auto at = [&](float share) {
      const auto want = static_cast<std::uint32_t>(share * static_cast<float>(total));
      std::uint32_t seen = 0;
      for (std::size_t i = 0; i < counts.size(); ++i) {
        seen += counts[i];
        if (seen > want) {
          return static_cast<float>(i) / 255.0F;
        }
      }
      return 1.0F;
    };
    const float low = at(0.01F);
    const float median = std::clamp(at(0.5F), 0.02F, 0.98F);
    const float high = at(0.99F);
    // Most of the way to a middle grey, not all of it: a night photo stays a night photo.
    const float bend = std::log(0.46F) / std::log(median);
    const auto rounded = [](float v) { return std::round(v * 100.0F) / 100.0F + 0.0F; };
    recipe.grade.brightness = rounded(std::clamp(-std::log2(bend) / 1.1F * 0.6F, -0.35F, 0.5F));
    recipe.grade.contrast = rounded(std::clamp((0.88F - (high - low)) * 0.9F, 0.0F, 0.45F));
    // A lamp or the sun may stay white; a sky comes back.
    if (const float share = static_cast<float>(lost) / static_cast<float>(total); share > 0.004F) {
      recipe.grade.highlights = -rounded(std::min(0.7F, 0.25F + (2.5F * share)));
    }
    return recipe;
  }

  void mend(std::uint8_t* rgba, Size size, int left, int top, std::span<const PatchPtr> patches, bool clear) {
    for (const PatchPtr& patch : patches) {
      const Picture& p = patch->picture;
      const int from = std::max(0, left - patch->x);
      const int to = std::min(p.width, left + size.width - patch->x);
      for (int y = std::max(0, top - patch->y); y < std::min(p.height, top + size.height - patch->y); ++y) {
        const std::uint8_t* source = p.rgba.data() + (((static_cast<std::size_t>(y) * static_cast<std::size_t>(p.width)) + static_cast<std::size_t>(from)) * 4);
        std::uint8_t* out = rgba +
            (((static_cast<std::size_t>(patch->y + y - top) * static_cast<std::size_t>(size.width)) + static_cast<std::size_t>(patch->x + from - left)) * 4);
        for (int x = from; x < to; ++x, source += 4, out += 4) {
          if (source[3] != 0) {
            clear ? std::memset(out, 0, 4) : std::memcpy(out, source, 4);
          }
        }
      }
    }
  }

  Picture render(const std::uint8_t* rgba, Size photo, const Recipe& recipe, unsigned threads, Beyond beyond, bool clear) {
    Picture out;
    if (rgba == nullptr || photo.width <= 0 || photo.height <= 0) {
      return out;
    }
    if (!recipe.patches.empty() && recipe.degrees == 0.0F && recipe.parts.empty()) {
      // Only the pixels that will show: a zoom asks for a small part of a large photo.
      const Size whole = turnedSize(photo, recipe.turns);
      const Size wanted = resultSize(photo, recipe);
      const Frame f = frameOf(recipe, whole);
      const int left = std::clamp(static_cast<int>(std::lround(f.left + (static_cast<float>(whole.width) / 2.0F))), 0, whole.width - wanted.width);
      const int top = std::clamp(static_cast<int>(std::lround(f.top + (static_cast<float>(whole.height) / 2.0F))), 0, whole.height - wanted.height);
      const auto a = pixelAt(photo, recipe, left, top);
      const auto b = pixelAt(photo, recipe, left + wanted.width - 1, top + wanted.height - 1);
      const auto across = static_cast<std::size_t>(photo.width);
      const auto [x0, x1] = std::minmax({a % across, b % across});
      const auto [y0, y1] = std::minmax({a / across, b / across});
      const Size part{.width = static_cast<int>(x1 - x0) + 1, .height = static_cast<int>(y1 - y0) + 1};
      const auto cut = [&](const std::uint8_t* from, bool leave) {
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(part.width) * static_cast<std::size_t>(part.height) * 4);
        const std::size_t row = static_cast<std::size_t>(part.width) * 4;
        for (std::size_t y = y0; y <= y1; ++y) {
          std::memcpy(pixels.data() + ((y - y0) * row), from + (((y * across) + x0) * 4), row);
        }
        mend(pixels.data(), part, static_cast<int>(x0), static_cast<int>(y0), recipe.patches, leave);
        return pixels;
      };
      const auto pixels = cut(rgba, clear);
      const auto past = beyond ? cut(beyond.rgba, true) : std::vector<std::uint8_t>();
      Recipe rest;
      rest.turns = recipe.turns;
      rest.mirror = recipe.mirror;
      rest.grade = recipe.grade;
      return render(pixels.data(), part, rest, threads, {.rgba = beyond ? past.data() : nullptr, .top = beyond.top});
    }
    if (!recipe.patches.empty()) {
      const auto copy = [&](const std::uint8_t* from, bool leave) {
        std::vector<std::uint8_t> pixels(from, from + (static_cast<std::size_t>(photo.width) * static_cast<std::size_t>(photo.height) * 4));
        mend(pixels.data(), photo, 0, 0, recipe.patches, leave);
        return pixels;
      };
      const auto pixels = copy(rgba, clear);
      const auto past = beyond ? copy(beyond.rgba, true) : std::vector<std::uint8_t>();
      Recipe rest = recipe;
      rest.patches.clear();
      return render(pixels.data(), photo, rest, threads, {.rgba = beyond ? past.data() : nullptr, .top = beyond.top});
    }
    const Size turned = turnedSize(photo, recipe.turns);
    const Size size = resultSize(photo, recipe);
    out.width = size.width;
    out.height = size.height;
    out.rgba.resize(static_cast<std::size_t>(size.width) * static_cast<std::size_t>(size.height) * 4);
    const Stride at = strideOf(photo, recipe);
    const Light tables = light(recipe.grade);
    const bool lit = recipe.grade != Grade{};
    const auto pixel = [&](const std::uint8_t* from, std::ptrdiff_t x, std::ptrdiff_t y) { return from + ((at.base + (x * at.dx) + (y * at.dy)) * 4); };
    const std::size_t rowBytes = static_cast<std::size_t>(size.width) * 4;

    // The parts' light, each pixel worked out in one go from the photo's own, so nothing is rounded twice.
    struct Lit {
      photo_parts::Cover cover;
      FineLight light;
      float back = 0.0F;
    };
    std::vector<Lit> parts;
    if (const Recipe used = worn(recipe); !used.parts.empty()) {
      const photo_parts::Guide guide(photo_parts::guidePicture(rgba, photo), photo_parts::kEnlarge);
      for (const Part& part : used.parts) {
        parts.push_back({.cover = photo_parts::Cover(guide, *part.mask), .light = FineLight(part.grade), .back = recovered(part.grade)});
      }
    }
    const bool deep = static_cast<bool>(beyond) && (lit || !parts.empty());
    const FineLight whole(parts.empty() && !deep ? Grade{} : recipe.grade);
    const float back = recovered(recipe.grade);
    // Where a pixel of the turned photo lies on the untouched one, 0 to 1, from its strides.
    const auto photoW = static_cast<float>(photo.width);
    const auto photoH = static_cast<float>(photo.height);
    const auto across = [&](std::ptrdiff_t stride) { return std::abs(stride) == 1 && photo.width > 1 ? static_cast<float>(stride) : 0.0F; };
    const auto down = [&](std::ptrdiff_t stride) { return std::abs(stride) == 1 && photo.width > 1 ? 0.0F : static_cast<float>(stride > 0 ? 1 : -1); };
    const float baseX = static_cast<float>(at.base % photo.width) + 0.5F;
    const float baseY = static_cast<float>(at.base / photo.width) + 0.5F;

    // `x`, `y` is the row's first pixel on the turned photo, `dx`, `dy` the way to its next; `past` the row of `beyond`.
    const auto finishRow = [&](std::uint8_t* row, const std::uint8_t* past, float x, float y, float dx, float dy) {
      const auto n = static_cast<std::size_t>(size.width);
      if (parts.empty() && !deep) {
        if (lit) {
          applyLight(row, row, n, tables);
        }
        return;
      }
      const float u = (baseX + (x * across(at.dx)) + (y * across(at.dy))) / photoW;
      const float v = (baseY + (x * down(at.dx)) + (y * down(at.dy))) / photoH;
      const float du = ((dx * across(at.dx)) + (dy * across(at.dy))) / photoW;
      const float dv = ((dx * down(at.dx)) + (dy * down(at.dy))) / photoH;
      static thread_local std::vector<float> covers;
      covers.resize(n * parts.size());
      std::array<bool, kMostParts> any{};
      bool some = false;
      for (std::size_t p = 0; p < parts.size() && p < any.size(); ++p) {
        any[p] = parts[p].cover.row(row, n, u, v, du, dv, covers.data() + (p * n));
        some = some || any[p];
      }
      if (!some && !deep) {
        if (lit) {
          applyLight(row, row, n, tables);
        }
        return;
      }
      for (std::size_t i = 0; i < n; ++i) {
        std::uint8_t* o = row + (i * 4);
        std::array<float, 3> colour{static_cast<float>(o[0]) / 255.0F, static_cast<float>(o[1]) / 255.0F, static_cast<float>(o[2]) / 255.0F};
        if (deep) {
          float stays = 1.0F - back;
          for (std::size_t p = 0; p < parts.size(); ++p) {
            stays *= any[p] ? 1.0F - (covers[(p * n) + i] * parts[p].back) : 1.0F;
          }
          colour = reached(o, past + (i * 4), beyond.top, 1.0F - stays);
        }
        if (lit) {
          colour = whole(colour);
        }
        for (std::size_t p = 0; p < parts.size(); ++p) {
          const float cover = any[p] ? covers[(p * n) + i] : 0.0F;
          if (cover > 0.0F) {
            const auto with = parts[p].light(colour);
            for (std::size_t c = 0; c < 3; ++c) {
              colour[c] += (with[c] - colour[c]) * cover;
            }
          }
        }
        for (std::size_t c = 0; c < 3; ++c) {
          o[c] = static_cast<std::uint8_t>(std::clamp((colour[c] * 255.0F) + 0.5F, 0.0F, 255.0F));
        }
      }
    };
    // The second picture's row, made like the first's.
    const auto pastRow = [&](const auto& taken) -> const std::uint8_t* {
      if (!deep) {
        return nullptr;
      }
      static thread_local std::vector<std::uint8_t> past;
      past.resize(rowBytes);
      taken(beyond.rgba, past.data());
      return past.data();
    };
    const auto straightRow = [&](int y, int left, int top) {
      const auto taken = [&](const std::uint8_t* from, std::uint8_t* row) {
        const std::uint8_t* p = pixel(from, left, top + y);
        if (at.dx == 1) {
          std::memcpy(row, p, rowBytes);
          return;
        }
        for (int x = 0; x < size.width; ++x, p += at.dx * 4) {
          std::memcpy(row + (static_cast<std::size_t>(x) * 4), p, 4);
        }
      };
      std::uint8_t* row = out.rgba.data() + (static_cast<std::size_t>(y) * rowBytes);
      taken(rgba, row);
      finishRow(row, pastRow(taken), static_cast<float>(left), static_cast<float>(top + y), 1.0F, 0.0F);
    };
    const float cosine = std::cos(radians(recipe.degrees));
    const float sine = std::sin(radians(recipe.degrees));
    const auto turnedRow = [&](int y) {
      const float py = (recipe.cy * static_cast<float>(turned.height)) + (static_cast<float>(y) + 0.5F - (static_cast<float>(size.height) / 2.0F));
      const float px0 = (recipe.cx * static_cast<float>(turned.width)) + (0.5F - (static_cast<float>(size.width) / 2.0F));
      const auto taken = [&](const std::uint8_t* from, std::uint8_t* row) {
        for (int x = 0; x < size.width; ++x) {
          const float px = px0 + static_cast<float>(x);
          const float sx = (px * cosine) + (py * sine) + (static_cast<float>(turned.width) / 2.0F) - 0.5F;
          const float sy = (py * cosine) - (px * sine) + (static_cast<float>(turned.height) / 2.0F) - 0.5F;
          const float fx = std::floor(sx);
          const float fy = std::floor(sy);
          const auto wx = weights(sx - fx);
          const auto wy = weights(sy - fy);
          std::array<float, 4> sum{};
          for (int j = 0; j < 4; ++j) {
            const auto yy = std::clamp<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(fy) + j - 1, 0, turned.height - 1);
            for (int i = 0; i < 4; ++i) {
              const auto xx = std::clamp<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(fx) + i - 1, 0, turned.width - 1);
              const std::uint8_t* p = pixel(from, xx, yy);
              // Colours count by their alpha, so a clear pixel's hidden colour does not bleed into the edge.
              const float w = wx[static_cast<std::size_t>(i)] * wy[static_cast<std::size_t>(j)];
              const float a = w * static_cast<float>(p[3]);
              sum[0] += a * static_cast<float>(p[0]);
              sum[1] += a * static_cast<float>(p[1]);
              sum[2] += a * static_cast<float>(p[2]);
              sum[3] += a;
            }
          }
          std::uint8_t* o = row + (static_cast<std::size_t>(x) * 4);
          const float alpha = std::clamp(sum[3], 0.0F, 255.0F);
          for (std::size_t c = 0; c < 3; ++c) {
            o[c] = alpha < 0.5F ? std::uint8_t{0} : static_cast<std::uint8_t>(std::clamp((sum[c] / sum[3]) + 0.5F, 0.0F, 255.0F));
          }
          o[3] = static_cast<std::uint8_t>(alpha + 0.5F);
        }
      };
      std::uint8_t* row = out.rgba.data() + (static_cast<std::size_t>(y) * rowBytes);
      taken(rgba, row);
      finishRow(row, pastRow(taken), (px0 * cosine) + (py * sine) + (static_cast<float>(turned.width) / 2.0F) - 0.5F,
                (py * cosine) - (px0 * sine) + (static_cast<float>(turned.height) / 2.0F) - 0.5F, cosine, -sine);
    };

    const Frame f = frameOf(recipe, turned);
    const int left = std::clamp(static_cast<int>(std::lround(f.left + (static_cast<float>(turned.width) / 2.0F))), 0, turned.width - size.width);
    const int top = std::clamp(static_cast<int>(std::lround(f.top + (static_cast<float>(turned.height) / 2.0F))), 0, turned.height - size.height);
    const auto rows = [&](int from, int to) {
      for (int y = from; y < to; ++y) {
        if (recipe.degrees == 0.0F) {
          straightRow(y, left, top);
        } else {
          turnedRow(y);
        }
      }
    };
    if (threads == 0) {
      threads = std::clamp(std::thread::hardware_concurrency(), 1U, 8U);
    }
    // A thread per share only pays for itself on a photo, not on a thumbnail.
    constexpr std::size_t kPixelsPerThread = 256 * 1024;
    const std::size_t pixels = out.rgba.size() / 4;
    const int shares = static_cast<int>(std::clamp<std::size_t>(pixels / kPixelsPerThread, 1, threads));
    std::vector<std::jthread> workers;
    for (int i = 1; i < shares; ++i) {
      workers.emplace_back(rows, size.height * i / shares, size.height * (i + 1) / shares);
    }
    rows(0, size.height / shares);
    workers.clear(); // joins
    return out;
  }

  Picture shrunk(const std::uint8_t* rgba, Size size, int width, int height) {
    Picture out{.rgba = {}, .width = std::clamp(width, 1, std::max(1, size.width)), .height = std::clamp(height, 1, std::max(1, size.height))};
    if (rgba == nullptr || size.width <= 0 || size.height <= 0) {
      return {};
    }
    out.rgba.resize(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height) * 4);
    const auto edge = [](int i, int parts, int side) { return static_cast<std::size_t>(static_cast<std::int64_t>(i) * side / parts); };
    const auto stride = static_cast<std::size_t>(size.width) * 4;
    std::uint8_t* o = out.rgba.data();
    for (int y = 0; y < out.height; ++y) {
      const std::size_t top = edge(y, out.height, size.height);
      const std::size_t bottom = edge(y + 1, out.height, size.height);
      for (int x = 0; x < out.width; ++x, o += 4) {
        const std::size_t left = edge(x, out.width, size.width);
        const std::size_t right = edge(x + 1, out.width, size.width);
        std::array<std::uint64_t, 4> sum{};
        for (std::size_t sy = top; sy < bottom; ++sy) {
          const std::uint8_t* p = rgba + (sy * stride) + (left * 4);
          for (std::size_t sx = left; sx < right; ++sx, p += 4) {
            const std::uint64_t a = p[3];
            sum[0] += a * p[0];
            sum[1] += a * p[1];
            sum[2] += a * p[2];
            sum[3] += a;
          }
        }
        const std::uint64_t count = (bottom - top) * (right - left);
        for (std::size_t c = 0; c < 3; ++c) {
          o[c] = sum[3] == 0 ? std::uint8_t{0} : static_cast<std::uint8_t>((sum[c] + (sum[3] / 2)) / sum[3]);
        }
        o[3] = static_cast<std::uint8_t>((sum[3] + (count / 2)) / count);
      }
    }
    return out;
  }

  Picture preview(const std::uint8_t* rgba, Size size, int longest) {
    const int side = std::max(size.width, size.height);
    if (side <= longest) {
      return shrunk(rgba, size, size.width, size.height);
    }
    const auto part = [&](int v) { return std::max(1, static_cast<int>(static_cast<std::int64_t>(v) * longest / side)); };
    return shrunk(rgba, size, part(size.width), part(size.height));
  }

  Picture mended(Picture preview, const std::uint8_t* rgba, Size size, std::span<const PatchPtr> patches, bool clear) {
    if (rgba == nullptr || preview.width <= 0 || preview.height <= 0) {
      return preview;
    }
    // As shrunk() counts: preview pixel i begins at photo pixel i * side / parts.
    const auto edge = [](int i, int parts, int side) { return static_cast<int>(static_cast<std::int64_t>(i) * side / parts); };
    for (const PatchPtr& patch : patches) {
      const auto first = [](int at, int parts, int side) { return static_cast<int>(static_cast<std::int64_t>(at) * parts / side); };
      const int left = first(patch->x, preview.width, size.width);
      const int top = first(patch->y, preview.height, size.height);
      const int right = std::min(preview.width, first(patch->x + patch->picture.width - 1, preview.width, size.width) + 2);
      const int bottom = std::min(preview.height, first(patch->y + patch->picture.height - 1, preview.height, size.height) + 2);
      const int x = edge(left, preview.width, size.width);
      const int y = edge(top, preview.height, size.height);
      const Size part{.width = edge(right, preview.width, size.width) - x, .height = edge(bottom, preview.height, size.height) - y};
      std::vector<std::uint8_t> pixels(static_cast<std::size_t>(part.width) * static_cast<std::size_t>(part.height) * 4);
      const auto row = static_cast<std::size_t>(part.width) * 4;
      for (int i = 0; i < part.height; ++i) {
        std::memcpy(pixels.data() + (static_cast<std::size_t>(i) * row),
                    rgba + (((static_cast<std::size_t>(y + i) * static_cast<std::size_t>(size.width)) + static_cast<std::size_t>(x)) * 4), row);
      }
      mend(pixels.data(), part, x, y, patches, clear);
      for (int v = top; v < bottom; ++v) {
        for (int u = left; u < right; ++u) {
          std::array<std::uint64_t, 4> sum{};
          std::uint64_t count = 0;
          for (int sy = edge(v, preview.height, size.height) - y; sy < edge(v + 1, preview.height, size.height) - y; ++sy) {
            for (int sx = edge(u, preview.width, size.width) - x; sx < edge(u + 1, preview.width, size.width) - x; ++sx, ++count) {
              const std::uint8_t* p = pixels.data() + (static_cast<std::size_t>(sy) * row) + (static_cast<std::size_t>(sx) * 4);
              for (std::size_t c = 0; c < 3; ++c) {
                sum[c] += static_cast<std::uint64_t>(p[c]) * p[3];
              }
              sum[3] += p[3];
            }
          }
          if (count == 0 || sum[3] == 0) {
            continue;
          }
          std::uint8_t* o = preview.rgba.data() + (((static_cast<std::size_t>(v) * static_cast<std::size_t>(preview.width)) + static_cast<std::size_t>(u)) * 4);
          for (std::size_t c = 0; c < 3; ++c) {
            o[c] = static_cast<std::uint8_t>((sum[c] + (sum[3] / 2)) / sum[3]);
          }
          o[3] = static_cast<std::uint8_t>((sum[3] + (count / 2)) / count);
        }
      }
    }
    return preview;
  }

} // namespace photo_edit
