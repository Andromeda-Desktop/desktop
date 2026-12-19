#include "layer/adapt_hold.h"
#include "protocols/glass_material.h"

#include "check.h"

#include <algorithm>
#include <cmath>
#include <random>

ANDROMEDA_TEST(shellGlassHasOneBlurAndNoSchemeDependency) {
  const auto island = glass::material(glass::Kind::Shape, {}, false);
  CHECK(std::abs(island.blurStrength - 0.30F) < 1e-5F);
  CHECK(glass::material(glass::Kind::Sheet, {}, false).level > island.level);
  CHECK(glass::popover({}, false).level < island.level);
  for (const auto kind : {glass::Kind::Shape, glass::Kind::Sheet, glass::Kind::Menu, glass::Kind::Tooltip}) {
    for (const bool light : {false, true}) {
      const auto m = glass::material(kind, {}, light);
      CHECK_EQ(m.blurStrength, island.blurStrength);
      CHECK_EQ(glass::material(kind, {.lens = 1.0F}, light).level, 1.0F);
      CHECK(m == glass::material(kind, {}, !light));
    }
  }
}

ANDROMEDA_TEST(windowBlurIsIndependentOfShellBlur) {
  for (const bool light : {false, true}) {
    for (const float shellBlur : {0.0F, 1.0F}) {
      const auto soft = glass::windowMaterial({.frost = 0.0F, .liquidBlur = shellBlur}, light);
      const auto strong = glass::windowMaterial({.frost = 1.0F, .liquidBlur = shellBlur}, light);
      CHECK(soft.blurStrength < 0.5F);
      CHECK(strong.blurStrength > soft.blurStrength);
      CHECK(soft.tint > 0.0F);
    }
  }
}

ANDROMEDA_TEST(backdropSamplesSettleAfterMotion) {
  std::mt19937 rng(20261217);
  adapt::Stream<float> stream;
  const auto near = [](float a, float b) { return std::abs(a - b) < glass::kAdaptDeadband; };
  for (int i = 0; i < 10000; ++i) {
    if (rng() % 50 == 0) {
      stream = {};
    }
    const float value = static_cast<float>(rng() % 257) / 256.0F;
    const bool sliding = rng() % 2 == 0;
    int due = 0;
    const bool send = adapt::due(stream, value, near, sliding, due);
    if (send) {
      CHECK(!stream.sent || !sliding);
      stream.sent = value;
    }
    CHECK(stream.sent.has_value());
    CHECK(near(*stream.sent, value) || (sliding && due > 0));
    CHECK(!adapt::due(stream, *stream.sent, near, false, due));
  }
}

ANDROMEDA_TEST(detailStrengthensTheHaloWithoutChangingTransmission) {
  CHECK(glass::shadowStrength(0.2F, 0.6F) > glass::shadowStrength(0.6F, 0.6F));
  CHECK(glass::shadowStrength(0.6F, 0.6F) > glass::shadowStrength(0.0F, 0.0F));
  CHECK(glass::shadowStrength(1.0F, 1.0F) == 1.0F);
}

ANDROMEDA_TEST(shellGlassHasNoColourFill) {
  for (const auto kind : {glass::Kind::Shape, glass::Kind::Sheet, glass::Kind::Menu, glass::Kind::Tooltip}) {
    for (const bool light : {true, false}) {
      for (const float slider : {0.0F, 0.5F, 1.0F}) {
        const auto m = glass::material(kind, {.liquidTint = slider}, light);
        CHECK_EQ(m.tint, 0.0F);
      }
      CHECK_EQ(glass::material(kind, {.reduceTransparency = true}, light).tint, 1.0F);
    }
  }
}

ANDROMEDA_TEST(glassTransmissionMatchesTheReferenceAtTheDefaultAndSpansClearToDense) {
  const auto at = [](float slider, float y, bool contrast = false) {
    const auto curve = glass::transmission(slider, contrast);
    return curve.a - curve.b * y;
  };
  CHECK(at(0.5F, 0.1F) >= 0.80F && at(0.5F, 0.1F) <= 0.90F);
  CHECK(at(0.5F, 1.0F) >= 0.65F && at(0.5F, 1.0F) <= 0.78F);
  CHECK(at(0.0F, 1.0F) >= 0.85F);
  CHECK(at(1.0F, 1.0F) <= 0.50F);
  for (const float slider : {0.0F, 0.5F, 1.0F}) {
    CHECK(at(slider, 1.0F, true) < at(slider, 1.0F));
  }
  for (int i = 0; i <= 100; ++i) {
    const float slider = static_cast<float>(i) / 100.0F;
    CHECK(at(slider, 1.0F) <= at(std::max(slider - 0.01F, 0.0F), 1.0F));
  }
}

ANDROMEDA_TEST(glassTransmissionPreservesDetailAcrossTheSlider) {
  for (int i = 0; i <= 200; ++i) {
    const auto curve = glass::transmission(static_cast<float>(i % 101) / 100.0F, i > 100);
    const auto ratio = [&](float y) { return curve.a - curve.b * y; };
    CHECK(ratio(0.0F) > ratio(1.0F));
    float previous = -1.0F;
    for (int j = 0; j <= 255; ++j) {
      const float input = static_cast<float>(j) / 255.0F;
      const float output = input * ratio(input);
      CHECK(output > previous);
      CHECK(output <= input);
      previous = output;
    }
  }
}

int main() { return RUN_TESTS(); }
