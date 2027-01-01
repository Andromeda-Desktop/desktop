#include "protocols/glass_material.h"
#include "scene/adapt_hold.h"

#include "check.h"

#include <algorithm>
#include <cmath>
#include <random>

// Every kind, tone, tint and density: the density never lowers the tint, and the Tint and Blur sliders of the kind keep
// their order over the whole slider.
ANDROMEDA_TEST(glassSlidersKeepTheirOrderAtEveryDensity) {
  constexpr int kSteps = 20;
  for (const auto kind : {glass::Kind::Shape, glass::Kind::Sheet, glass::Kind::Menu, glass::Kind::Tooltip}) {
    for (const bool light : {true, false}) {
      for (int d = 0; d <= kSteps; ++d) {
        const float density = static_cast<float>(d) / kSteps;
        float tint = -1.0F;
        float blur = -1.0F;
        for (int i = 0; i <= kSteps; ++i) {
          const float v = static_cast<float>(i) / kSteps;
          const glass::Material m =
              glass::material(kind, {.tint = v, .blur = v, .windowTint = v, .windowBlur = v}, light);
          const float out = glass::denser(m.tint, density, m.dense);
          CHECK(out >= m.tint);
          CHECK(out <= 1.0F);
          CHECK(out > tint);
          CHECK(m.blurStrength > blur);
          tint = out;
          blur = m.blurStrength;
        }
      }
    }
  }
}

ANDROMEDA_TEST(oldGlassStylesKeepTheirSliderPositions) {
  const auto check = [](const glass::OldSettings& old, const glass::Sliders& want) {
    const glass::Sliders got = glass::convert(old);
    CHECK(std::abs(got.tint - want.tint) < 1e-6);
    CHECK(std::abs(got.blur - want.blur) < 1e-6);
    CHECK(std::abs(got.lens - want.lens) < 1e-6);
    CHECK(std::abs(got.windowTint - want.windowTint) < 1e-6);
    CHECK(std::abs(got.windowBlur - want.windowBlur) < 1e-6);
  };
  const double a = 0.3 * 0.9 / 0.7;
  check({}, {.tint = 0.0, .blur = 0.5, .lens = 0.5, .windowTint = 0.5, .windowBlur = (1.0 - a) / 1.5});
  check(
      {.liquidTint = 0.8, .liquidBlur = 0.55, .liquid = 0.9},
      {.tint = 0.6, .blur = 0.75, .lens = 0.9, .windowTint = 0.8, .windowBlur = 0.5 + 2.0 * (0.25 - 0.3 * 0.45 / 0.7)}
  );
  check(
      {.style = glass::OldStyle::Clear, .liquidBlur = 1.0, .glass = 0.2},
      {.tint = 0.0, .blur = 1.0, .lens = 0.5, .windowTint = 0.2, .windowBlur = 1.0}
  );
  check(
      {.style = glass::OldStyle::Tinted, .glass = 0.9, .frost = 0.1},
      {.tint = 0.5, .blur = 0.5, .lens = 0.5, .windowTint = 0.5, .windowBlur = 0.5}
  );
  check(
      {.style = glass::OldStyle::Frosted, .glass = 0.84, .frost = 0.6},
      {.tint = 0.92, .blur = 0.3, .lens = 0.5, .windowTint = 0.84, .windowBlur = 0.6}
  );
}

// A converted Liquid Blur draws the blur it drew before, on shapes and on app windows, and older apps read it back.
ANDROMEDA_TEST(convertedLiquidBlurKeepsItsLook) {
  for (const double old : {0.1, 0.3, 0.5, 0.8, 1.0}) {
    const glass::Sliders s = glass::convert({.liquidBlur = old});
    const glass::Settings settings{
        .blur = static_cast<float>(s.blur), .windowBlur = static_cast<float>(s.windowBlur)
    };
    const float shape = glass::material(glass::Kind::Shape, settings, false).clarity;
    CHECK(std::abs(shape - std::lerp(0.85F, 0.45F, static_cast<float>(old))) < 1e-5F);
    const float window = glass::material(glass::Kind::Sheet, settings, false).clarity;
    CHECK(std::abs(window - 0.3F * (1.0F - static_cast<float>(old))) < 1e-5F);
    CHECK(std::abs(glass::oldLiquidBlur(s.windowBlur) - old) < 1e-9);
  }
}

namespace {
  using Ms = std::chrono::milliseconds;
  constexpr float kFlip = 0.55F;

  // Offers `value` at `ms`; on delivery the client takes its ink from it, as the shell's bar does. Returns whether it went.
  bool offer(adapt::BareStream& stream, glass::Ink& client, float value, int ms, bool moving, int& dueMs) {
    if (!adapt::due(stream, value, kFlip, moving, adapt::Clock::time_point{} + Ms(ms), dueMs)) {
      return false;
    }
    stream.deliver(value);
    client = glass::bareInk(adapt::onWire(value), kFlip);
    return true;
  }

  // The ink a bar ends with when `value` stays behind it from `ms` on, looked at only when asked to.
  glass::Ink settle(adapt::BareStream& stream, glass::Ink client, float value, int ms) {
    for (int looks = 0; looks < 8; ++looks) {
      int dueMs = 0;
      (void)offer(stream, client, value, ms, false, dueMs);
      if (dueMs == 0) {
        break;
      }
      ms += dueMs;
    }
    return client;
  }
} // namespace

// The bar on one wallpaper has one ink (user, 2026-12-28): after any walk over other backdrops and through workspace
// slides, the wallpaper gives the ink it gives a new bar, also right beside the flip point and with no further sample.
ANDROMEDA_TEST(oneWallpaperGivesOneInk) {
  std::mt19937 rng(20261228);
  std::uniform_real_distribution<float> unit(0.0F, 1.0F);
  for (int run = 0; run < 3000; ++run) {
    const float wallpaper = run % 2 == 0 ? unit(rng) : kFlip + 0.1F * (unit(rng) - 0.5F);
    adapt::BareStream fresh;
    const glass::Ink want = settle(fresh, glass::Ink::White, wallpaper, 0);
    CHECK(want == glass::bareInk(adapt::onWire(wallpaper), kFlip));

    adapt::BareStream stream;
    glass::Ink client = glass::Ink::White;
    int nowMs = 0;
    for (int step = 0; step < 40; ++step) {
      int dueMs = 0;
      const float value = unit(rng) < 0.5F ? wallpaper + 0.08F * (unit(rng) - 0.5F) : unit(rng);
      (void)offer(stream, client, value, nowMs, unit(rng) < 0.3F, dueMs);
      nowMs += 16 + static_cast<int>(unit(rng) * 300.0F);
    }
    CHECK(settle(stream, client, wallpaper, nowMs) == want);
  }
}

// Random backdrops (drift, one-sample spikes, jumps round the flip point), samples 80-120 ms apart, looks when asked for
// one, and motion: the ink changes only after every sample for the whole hold asked for it, never in motion, and no
// later than the first look after that; a step that keeps the ink never waits.
ANDROMEDA_TEST(bareInkChangesOnlyOnceItLasts) {
  std::mt19937 rng(20261217);
  std::uniform_real_distribution<float> unit(0.0F, 1.0F);
  int changes = 0;
  for (int run = 0; run < 3000; ++run) {
    adapt::BareStream stream;
    glass::Ink client = glass::Ink::White;
    float value = 0.4F + 0.3F * unit(rng);
    std::optional<int> asked; // every look since then asked for the other ink, at rest
    bool moving = false;
    int nowMs = 0;
    int nextSample = 0;
    int dueAt = -1;
    for (int step = 0; step < 300; ++step) {
      nowMs = dueAt >= 0 ? std::min(nextSample, dueAt) : nextSample;
      if (nowMs == nextSample) {
        nextSample += 80 + static_cast<int>(unit(rng) * 40.0F);
        const float mode = unit(rng);
        value = mode < 0.1F ? unit(rng) : mode < 0.3F ? kFlip + 0.12F * (unit(rng) - 0.5F) : value + 0.01F * (unit(rng) - 0.5F);
        value = std::clamp(value, 0.0F, 1.0F);
        moving = unit(rng) < 0.05F ? !moving : moving;
      }
      const glass::Ink before = client;
      const bool first = !stream.sent;
      const float sent = stream.sent.value_or(0.0F);
      const bool other = !first && glass::bareInk(adapt::onWire(value), kFlip) != client;
      if (!other || moving) {
        asked.reset();
      } else if (!asked) {
        asked = nowMs;
      }
      const bool lasted = asked && nowMs - *asked >= adapt::bareHoldMs(adapt::onWire(value), kFlip);
      int dueMs = 0;
      const bool went = offer(stream, client, value, nowMs, moving, dueMs);
      dueAt = dueMs > 0 ? nowMs + dueMs : -1;
      if (first) {
        CHECK(went);
        continue;
      }
      CHECK_EQ(client != before, lasted);
      CHECK(!went || !moving);
      if (!other && !moving) {
        CHECK_EQ(went, std::abs(adapt::onWire(value) - sent) >= glass::kAdaptDeadband);
      }
      CHECK(!other || went || dueMs > 0);
      if (client != before) {
        ++changes;
        asked.reset();
      }
    }
  }
  CHECK(changes > 1000);
}

// Black ink needs four fifths of the whole group's area over a bright backdrop, however the area splits into islands.
ANDROMEDA_TEST(groupInkWeighsIslandsByArea) {
  std::vector<adapt::Patch> mostlyBright{{0.95F, 300.0F}, {0.10F, 60.0F}};
  CHECK(glass::nextInk(glass::Ink::White, adapt::brightOver(mostlyBright)) == glass::Ink::Black);
  std::vector<adapt::Patch> split{{0.95F, 300.0F}, {0.10F, 100.0F}};
  CHECK(glass::nextInk(glass::Ink::White, adapt::brightOver(split)) == glass::Ink::White);
  std::vector<adapt::Patch> none;
  CHECK(glass::nextInk(glass::Ink::White, adapt::brightOver(none)) == glass::Ink::White);
}

// Random backdrops with spikes and motion: the first measurement counts at once; a flip never comes in motion, before
// the backdrop stood past the band at rest for the full hold, or within the rest after the last flip, and it does come
// at the first look after all three allow it.
ANDROMEDA_TEST(inkFlipsOnlyAfterHoldAndRest) {
  std::mt19937 rng(20261222);
  std::uniform_real_distribution<float> unit(0.0F, 1.0F);
  int flips = 0;
  for (int run = 0; run < 2000; ++run) {
    adapt::InkHold hold;
    glass::Ink ink = glass::Ink::White;
    std::optional<int> crossed;
    std::optional<int> flipped;
    float bright = unit(rng);
    bool moving = false;
    int nowMs = 0;
    for (int step = 0; step < 300; ++step) {
      if (unit(rng) < 0.1F) {
        bright = unit(rng);
      }
      if (unit(rng) < 0.05F) {
        moving = !moving;
      }
      int dueMs = 0;
      const bool first = !hold.decided();
      const glass::Ink to = glass::nextInk(ink, bright);
      const bool changed = hold.measure(bright, moving, adapt::Clock::time_point{} + Ms(nowMs), dueMs);
      if (first) {
        CHECK(changed);
        ink = to;
        CHECK(hold.ink() == ink);
      } else {
        if (to == ink || moving) {
          crossed.reset();
        } else if (!crossed) {
          crossed = nowMs;
        }
        const bool allowed = crossed && nowMs - *crossed >= glass::kAdaptFlipHoldMs
            && (!flipped || nowMs - *flipped >= adapt::InkHold::kInkRestMs);
        CHECK_EQ(changed, allowed);
        CHECK_EQ(dueMs > 0, to != ink && !allowed);
        if (changed) {
          ink = to;
          crossed.reset();
          flipped = nowMs;
          ++flips;
        }
        CHECK(hold.ink() == ink);
      }
      nowMs += 16 + static_cast<int>(unit(rng) * 84.0F);
    }
  }
  CHECK(flips > 1000);
}

// The range a bare bar frosts by: the first at once, then at rest never further from what was measured than the step the
// bar allows for, and nothing in motion.
ANDROMEDA_TEST(rangeStaysWithinAStep) {
  std::mt19937 rng(20270102);
  std::uniform_real_distribution<float> unit(0.0F, 1.0F);
  for (int run = 0; run < 2000; ++run) {
    adapt::RangeStream stream;
    int nowMs = 0;
    float darkest = unit(rng);
    for (int step = 0; step < 50; ++step) {
      darkest = unit(rng) < 0.7F ? std::clamp(darkest + 0.03F * (unit(rng) - 0.5F), 0.0F, 1.0F) : unit(rng);
      const float brightest = darkest + (1.0F - darkest) * unit(rng);
      const bool moving = step > 0 && unit(rng) < 0.3F;
      const auto before = stream.sent;
      const auto look = [&](bool slides) {
        int dueMs = 0;
        if (adapt::due(stream, darkest, brightest, slides, adapt::Clock::time_point{} + Ms(nowMs), dueMs)) {
          CHECK(!slides);
          stream.deliver(darkest, brightest);
        }
        return dueMs;
      };
      int dueMs = look(moving);
      const bool near = stream.sent && std::abs(stream.sent->first - darkest) <= adapt::kRangeStep + 0.004F
          && std::abs(stream.sent->second - brightest) <= adapt::kRangeStep + 0.004F;
      CHECK(near || (moving && dueMs > 0 && stream.sent == before));
      if (unit(rng) < 0.3F) {
        // What stays ends with the client exactly, after the looks the stream asks for.
        for (int looks = 0; dueMs > 0 && looks < 4; ++looks) {
          nowMs += dueMs;
          dueMs = look(false);
        }
        CHECK(stream.sent == std::pair(adapt::onWire(darkest), adapt::onWire(brightest)));
      }
      nowMs += 16 + static_cast<int>(unit(rng) * 300.0F);
    }
  }
}

int main() { return RUN_TESTS(); }
