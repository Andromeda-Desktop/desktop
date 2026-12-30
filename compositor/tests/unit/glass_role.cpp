#include "protocols/glass_role.h"

#include "check.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace {
  using namespace glass;

  constexpr Role kRoles[] = {Role::Bar,   Role::Dock,   Role::Module, Role::Menu,
                             Role::Panel, Role::Notice, Role::Tip,    Role::Clock};
  constexpr Ink kInks[] = {Ink::White, Ink::Black};

  // Least contrast of primary text, by role, over the worst backdrop: white ink, black ink, white ink on smoky glass.
  // Light clock glass carries no text, the digits are the glass: black ink has no floor there.
  constexpr float kFloor[kRoleCount][3] = {{3.9F, 3.4F, 3.9F}, {2.8F, 2.7F, 2.8F}, {3.2F, 3.4F, 3.2F},
                                           {3.9F, 4.5F, 6.4F}, {4.0F, 4.9F, 6.6F}, {5.2F, 6.4F, 7.2F},
                                           {12.0F, 14.0F, 12.0F}, {4.2F, 0.0F, 4.2F}};

  std::vector<RoleSettings> everySetting() {
    std::vector<RoleSettings> all;
    for (int tint = 0; tint <= 10; ++tint) {
      for (const float other : {0.0F, 0.5F, 1.0F}) {
        for (const bool contrast : {false, true}) {
          for (const bool solid : {false, true}) {
            all.push_back({.tint = static_cast<float>(tint) / 10.0F, .blur = other, .lens = other, .edgeLight = other, .reduceTransparency = solid, .increaseContrast = contrast});
          }
        }
      }
    }
    return all;
  }
} // namespace

ANDROMEDA_TEST(noSettingTakesTextBelowItsRolesFloor) {
  for (const Role role : kRoles) {
    for (const RoleSettings& s : everySetting()) {
      for (const Ink ink : kInks) {
        CHECK(worstContrast(recipe(role, s).range(ink), ink, 1.0F) >= kFloor[static_cast<int>(role)][static_cast<int>(ink)]);
      }
      CHECK(worstContrast(recipe(role, s, 1.0F).white, Ink::White, 1.0F) >= kFloor[static_cast<int>(role)][2]);
    }
  }
}

ANDROMEDA_TEST(smokeOnlyDarkensDarkGlass) {
  for (const Role role : kRoles) {
    for (const RoleSettings& s : everySetting()) {
      const Recipe clear = recipe(role, s);
      const Recipe smoky = recipe(role, s, 1.0F);
      CHECK(clear.black == smoky.black);
      CHECK(choosesAtOpen(role) || clear == smoky);
      CHECK(tone(smoky.white, Ink::White, 1.0F) <= tone(clear.white, Ink::White, 1.0F));
    }
  }
}

ANDROMEDA_TEST(glassNeverLeavesItsRangeAndNeverInvertsTheBackdrop) {
  for (const Role role : kRoles) {
    for (const RoleSettings& s : everySetting()) {
      for (const Ink ink : kInks) {
        const Range range = recipe(role, s).range(ink);
        float previous = -1.0F;
        for (int i = 0; i <= 255; ++i) {
          const float out = tone(range, ink, static_cast<float>(i) / 255.0F);
          CHECK(out >= range.lo - 1e-5F);
          CHECK(out <= range.hi + 1e-5F);
          CHECK(out >= previous - 1e-5F);
          previous = out;
        }
      }
    }
  }
}

ANDROMEDA_TEST(moreTintNeverMakesTextHarderToRead) {
  for (const Role role : kRoles) {
    for (const Ink ink : kInks) {
      float previous = 0.0F;
      for (int i = 0; i <= 20; ++i) {
        const float c = worstContrast(recipe(role, {.tint = static_cast<float>(i) / 20.0F}).range(ink), ink, 1.0F);
        CHECK(c >= previous - 1e-4F);
        previous = c;
      }
    }
  }
}

// The tip is one fixed tone, so Tint leaves it.
ANDROMEDA_TEST(everyStepOfTintAndBlurMovesTheGlassOneWay) {
  for (const Role role : kRoles) {
    Recipe tint = recipe(role, {.tint = 0.0F});
    Recipe blur = recipe(role, {.blur = 0.0F});
    for (int i = 1; i <= 20; ++i) {
      const float v = static_cast<float>(i) / 20.0F;
      const Recipe tinted = recipe(role, {.tint = v});
      if (role != Role::Tip) {
        CHECK(tinted.blur > tint.blur);
        CHECK(tinted.white.hi < tint.white.hi);
        CHECK(tinted.black.lo > tint.black.lo);
      }
      tint = tinted;
      const Recipe blurred = recipe(role, {.blur = v});
      CHECK(blurred.blur > blur.blur);
      blur = blurred;
    }
  }
}

ANDROMEDA_TEST(increaseContrastHoldsSecondaryText) {
  for (const Role role : kRoles) {
    for (RoleSettings s : everySetting()) {
      s.increaseContrast = true;
      s.reduceTransparency = false;
      for (const Ink ink : kInks) {
        CHECK(worstContrast(recipe(role, s).range(ink), ink, secondaryAlpha(ink)) >= 4.5F);
      }
    }
  }
}

ANDROMEDA_TEST(reduceTransparencyShowsNothingOfTheBackdrop) {
  for (const Role role : kRoles) {
    const Recipe r = recipe(role, {.reduceTransparency = true});
    CHECK(r.solid);
    for (const Ink ink : kInks) {
      CHECK_EQ(tone(r.range(ink), ink, 0.0F), tone(r.range(ink), ink, 1.0F));
    }
  }
}

ANDROMEDA_TEST(inkHoldsInsideTheBandAndMidTonesKeepWhite) {
  CHECK(nextInk(Ink::White, 0.70F) == Ink::White);
  CHECK(nextInk(Ink::Black, 0.70F) == Ink::Black);
  CHECK(nextInk(Ink::White, 0.90F) == Ink::Black);
  CHECK(nextInk(Ink::Black, 0.50F) == Ink::White);
}

// The clock's glass is read against its backdrop, not through an ink on it: it takes the glass that stands out more,
// light glass (Ink::Black) or dark, and keeps the one it has 0.045 either side of where both stand out equally. Its rim
// and the dark line round it carry the rest: together every edge stands out 3 to 1 (glass_clock_edge.sh).
ANDROMEDA_TEST(clockGlassStandsOutFromAnyBackdrop) {
  const Recipe clock = recipe(Role::Clock, {});
  const auto light = [](float v) { return v <= 0.04045F ? v / 12.92F : std::pow((v + 0.055F) / 1.055F, 2.4F); };
  const auto contrast = [&](Ink glass, float backdrop) {
    const float a = light(tone(clock.range(glass), glass, backdrop)) + 0.05F;
    const float b = light(backdrop) + 0.05F;
    return std::max(a, b) / std::min(a, b);
  };
  float equal = 0.0F;
  while (equal < 1.0F && contrast(Ink::Black, equal) >= contrast(Ink::White, equal)) {
    equal += 0.001F;
  }
  for (int i = 0; i <= 1000; ++i) {
    const float backdrop = static_cast<float>(i) / 1000.0F;
    for (const Ink before : kInks) {
      const Ink glass = nextClockGlass(before, backdrop, clock);
      CHECK(contrast(glass, backdrop) >= 2.15F);
      if (backdrop < equal - 0.047F) {
        CHECK(glass == Ink::Black);
      } else if (backdrop > equal + 0.047F) {
        CHECK(glass == Ink::White);
      } else if (std::abs(backdrop - equal) < 0.043F) {
        CHECK(glass == before);
      }
    }
  }
}

// Clear, not milky: over a dark picture light glass stays dark enough to see through, and it keeps the picture's colour.
ANDROMEDA_TEST(clockGlassIsClear) {
  const Recipe clock = recipe(Role::Clock, {});
  CHECK(tone(clock.black, Ink::Black, 0.1F) < 0.45F);
  CHECK(tone(clock.white, Ink::White, 0.9F) > 0.42F);
  const std::array<float, 3> sky = face(clock.black, Ink::Black, {0.0F, 0.35F, 0.6F});
  CHECK(sky[2] - sky[0] > 0.6F);
  CHECK(tone(recipe(Role::Clock, {.increaseContrast = true}).black, Ink::Black, 0.0F) > 0.5F);
}

ANDROMEDA_TEST(clockKeepsItsWholeRimAtTheDefaultEdgeLight) {
  const float whole = recipe(Role::Clock, {.edgeLight = 1.0F}).rim;
  CHECK(whole > 0.0F);
  CHECK(recipe(Role::Clock, {}).rim == whole);
  CHECK(recipe(Role::Clock, {.edgeLight = 0.25F}).rim < whole);
  CHECK(recipe(Role::Clock, {.edgeLight = 0.0F}).rim == 0.0F);
}

int main() { return RUN_TESTS(); }
