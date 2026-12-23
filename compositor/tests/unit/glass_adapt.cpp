#include "layer/adapt_hold.h"
#include "protocols/glass_material.h"

#include "check.h"

#include <algorithm>
#include <cmath>
#include <random>

// Every kind, style, tone, tint and density: the density never lowers the tint and keeps the slider order.
ANDROMEDA_TEST(densityKeepsSliderOrderAndLegibilityFloor) {
  constexpr int kSteps = 20;
  for (const auto kind : {glass::Kind::Shape, glass::Kind::Sheet, glass::Kind::Menu, glass::Kind::Tooltip}) {
    for (const auto style : {glass::Style::Frosted, glass::Style::Liquid, glass::Style::Clear, glass::Style::Tinted}) {
      for (const bool light : {true, false}) {
        const float dense = glass::denseLift(kind, style, light);
        const int tone = light ? 0 : 1;
        const bool liquidShape = style == glass::Style::Liquid && kind == glass::Kind::Shape;
        const float lowest = style == glass::Style::Clear || liquidShape ? glass::kClearTint
            : style == glass::Style::Tinted                              ? glass::kTintedTint[tone]
                                                                         : glass::kLowestTint[tone];
        for (int d = 0; d <= kSteps; ++d) {
          const float density = static_cast<float>(d) / kSteps;
          float previous = -1.0F;
          for (int i = 0; i <= kSteps; ++i) {
            const float tint = std::lerp(lowest, 0.99F, static_cast<float>(i) / kSteps);
            const float out = glass::denser(tint, density, dense);
            CHECK(out >= tint);
            CHECK(out <= 1.0F);
            CHECK(out > previous);
            previous = out;
          }
        }
      }
    }
  }
}

// Under Clear an app window blurs by the Clear Blur slider, the only one Clear shows; the hidden Frosted Blur is ignored.
ANDROMEDA_TEST(clearWindowBlurFollowsClearSlider) {
  for (const float hidden : {0.0F, 1.0F}) {
    glass::Settings sharp{.style = glass::Style::Clear, .frost = hidden, .liquidBlur = 0.0F};
    glass::Settings soft{.style = glass::Style::Clear, .frost = hidden, .liquidBlur = 1.0F};
    const float sharpBlur = glass::material(glass::Kind::Sheet, glass::windowSettings(sharp), false).blurStrength;
    const float softBlur = glass::material(glass::Kind::Sheet, glass::windowSettings(soft), false).blurStrength;
    CHECK(sharpBlur < 0.5F);
    CHECK(softBlur > sharpBlur);
  }
}

namespace {
  using Ms = std::chrono::milliseconds;

  bool nearValue(float a, float b) { return std::abs(a - b) < glass::kAdaptDeadband; }

  // Offers `value` at `ms`; on delivery the client runs compactTone as the shell does. Returns whether it went.
  bool offer(adapt::Stream<float>& stream, glass::Tone& client, float value, int ms, bool sliding, int& dueMs) {
    if (!adapt::due(stream, value, value, nearValue, sliding, adapt::Clock::time_point{} + Ms(ms), dueMs)) {
      return false;
    }
    stream.deliver(value, value);
    client = glass::compactTone(client, adapt::onWire(value));
    return true;
  }
} // namespace

// Random backdrops (drift, ramps, one-sample spikes, jumps around the tone band), probe samples 80-120 ms apart, frame
// polls between them, rechecks when asked, and slides: the stream always knows the client's tone, a flip goes only after
// every sample for a full hold pointed to it and no later than the first look after that, a move that keeps the tone
// never waits, and nothing goes during a slide.
ANDROMEDA_TEST(adaptHoldTracksClientToneAndFlipsOnTime) {
  std::mt19937 rng(20261217);
  std::uniform_real_distribution<float> unit(0.0F, 1.0F);
  for (int run = 0; run < 3000; ++run) {
    adapt::Stream<float> stream;
    glass::Tone client = glass::Tone::Scheme;
    float value = 0.3F + 0.3F * unit(rng);
    float target = value;
    std::optional<float> spikeReturn;
    std::optional<glass::Tone> crossTo; // every sample since crossSince pointed the client to this tone
    int crossSince = 0;
    bool sliding = false;
    int nowMs = 0;
    int nextSample = 0;
    int dueAt = -1;
    for (int step = 0; step < 300; ++step) {
      const int nextFrame = nowMs + 16;
      int at = std::min(nextSample, nextFrame);
      if (dueAt >= 0) {
        at = std::min(at, dueAt);
      }
      nowMs = at;
      if (nowMs == nextSample) {
        nextSample += 80 + static_cast<int>(unit(rng) * 40.0F);
        const float mode = unit(rng);
        if (spikeReturn) {
          value = *spikeReturn;
          spikeReturn.reset();
        } else if (mode < 0.15F) {
          spikeReturn = value;
          value = value < 0.45F ? 0.5F + 0.4F * unit(rng) : 0.4F * unit(rng);
        } else if (mode < 0.25F) {
          value = 0.3F + 0.3F * unit(rng);
        } else if (mode < 0.35F) {
          target = 0.3F + 0.3F * unit(rng);
        } else {
          value = std::clamp(value + (target - value) * 0.3F + 0.02F * (unit(rng) - 0.5F), 0.0F, 1.0F);
        }
        if (unit(rng) < 0.03F) {
          sliding = !sliding;
        }
      }
      const glass::Tone before = client;
      const glass::Tone to = glass::compactTone(client, adapt::onWire(value));
      if (to == client) {
        crossTo.reset();
      } else if (crossTo != to) {
        crossTo = to;
        crossSince = nowMs;
      }
      int dueMs = 0;
      const bool first = !stream.sent;
      const bool went = offer(stream, client, value, nowMs, sliding, dueMs);
      dueAt = dueMs > 0 ? nowMs + dueMs : -1;
      CHECK(stream.tone == client);
      CHECK(!went || first || !sliding);
      if (went && !first && client != before) {
        CHECK(crossTo == client);
        CHECK(nowMs - crossSince >= glass::kAdaptFlipHoldMs);
      }
      if (client != before || first) {
        crossTo.reset();
      }
      if (!sliding && crossTo && nowMs - crossSince >= glass::kAdaptFlipHoldMs) {
        CHECK(false);
      }
      if (!sliding && !crossTo) {
        CHECK(nearValue(*stream.sent, value));
      }
    }
  }
}

// Islands over one backdrop that brightens through the band flip together, kAdaptFlipHoldMs after the backdrop crossed,
// though one last saw 0.441 and the other 0.453, and though the backdrop is still brightening when they flip.
ANDROMEDA_TEST(adaptHoldFlipsNeighboursTogetherDuringARamp) {
  adapt::Stream<float> a;
  adapt::Stream<float> b;
  glass::Tone toneA = glass::Tone::Scheme;
  glass::Tone toneB = glass::Tone::Scheme;
  int dueMs = 0;
  CHECK(offer(a, toneA, 0.40F, 0, false, dueMs));
  CHECK(offer(b, toneB, 0.40F, 0, false, dueMs));
  CHECK(offer(a, toneA, 0.441F, 100, false, dueMs));
  CHECK(offer(b, toneB, 0.453F, 100, false, dueMs));
  CHECK(toneA == glass::Tone::Dark);
  CHECK(toneB == glass::Tone::Dark);
  int flippedA = -1;
  int flippedB = -1;
  for (int ms = 200; ms <= 1000; ms += 16) {
    const float ramp = std::min(0.47F + 0.0004F * static_cast<float>(ms - 200), 0.80F);
    if (offer(a, toneA, ramp, ms, false, dueMs) && toneA == glass::Tone::Light && flippedA < 0) {
      flippedA = ms;
    }
    if (offer(b, toneB, ramp, ms, false, dueMs) && toneB == glass::Tone::Light && flippedB < 0) {
      flippedB = ms;
    }
  }
  const int crossed = 200 + 16 * 2; // the first frame at or above 0.48
  CHECK_EQ(flippedA, flippedB);
  CHECK(flippedA >= crossed + glass::kAdaptFlipHoldMs);
  CHECK(flippedA < crossed + glass::kAdaptFlipHoldMs + 16);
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

int main() { return RUN_TESTS(); }
