#include "tests/test_check.h"
#include "tests/test_main.h"
#include "shell/auth/auth_layout.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace {

  bool near(float a, float b) { return std::abs(a - b) <= 4.0F; }

  // WCAG contrast of `ink` over an sRGB grey.
  float contrast(float grey, const Color& ink) {
    const auto linear = [](float c) { return c <= 0.04045F ? c / 12.92F : std::pow((c + 0.055F) / 1.055F, 2.4F); };
    const auto over = [&](float channel) { return linear(grey + (channel - grey) * ink.a); };
    const float text = 0.2126F * over(ink.r) + 0.7152F * over(ink.g) + 0.0722F * over(ink.b) + 0.05F;
    const float back = linear(grey) + 0.05F;
    return std::max(text, back) / std::min(text, back);
  }

  // Top of the account column (avatar), or of the reason card above it.
  float accountTop(const AuthPlacement& p, float s, bool reasonCard) {
    return p.capsule.y - 112.0F * s - (reasonCard ? 100.0F * s : 0.0F);
  }

  float contentBottom(const AuthPlacement& p) {
    float bottom = p.clock ? p.clockY + p.clockSize : 0.0F;
    if (!p.media.empty()) {
      bottom = p.media.bottom();
    }
    if (!p.chips.empty()) {
      bottom = p.chips.bottom();
    }
    return bottom;
  }

} // namespace

// Boxes against .agent/mockups/lockscreen.html section 1 (1280 x 800, scale 1), within 4 px.
TEST_MAIN(auth_layout) {
  {
    const AuthPlacement p = placeAuth({.sw = 1280, .sh = 800, .scale = 1, .media = true, .chips = true});
    TEST_CHECK(near(p.date.y, 172));
    TEST_CHECK(near(p.clockY, 200));
    TEST_CHECK(near(p.media.x, 460) && near(p.media.y, 300) && near(p.media.w, 360));
    TEST_CHECK(near(p.chips.y, 372));
    TEST_CHECK(near(accountTop(p, 1, false), 468));
    TEST_CHECK(near(p.capsule.x, 520) && near(p.capsule.w, 240) && near(p.capsule.h, 40));
    TEST_CHECK(near(p.sessionButton.right(), 1256) && near(p.sessionButton.bottom(), 776));
  }
  {
    const AuthPlacement p = placeAuth({.layout = AuthLayout::Glance, .sw = 1280, .sh = 800, .scale = 1, .cards = 4});
    TEST_CHECK(!p.clockCentred && near(p.clockX, 96));
    TEST_CHECK(near(p.date.y, 120));
    TEST_CHECK(near(p.cards.x, 96) && near(p.cards.y, 252) && near(p.cards.w, 400));
    TEST_CHECK(near(p.glanceHintY + 16, 728));
    TEST_CHECK(near(p.sheet.w, 360) && near(p.sheet.x + p.sheet.w * 0.5F, 640) && near(p.sheet.y + p.sheet.h * 0.5F, 400));
  }
  {
    const AuthPlacement p = placeAuth({.layout = AuthLayout::Split, .sw = 1280, .sh = 800, .scale = 1, .cards = 3});
    TEST_CHECK(p.layout == AuthLayout::Split);
    TEST_CHECK(near(p.date.y, 298) && near(p.clockY, 326) && near(p.clockSize, 96));
    TEST_CHECK(near(p.cards.y, 446) && near(p.cards.w, 352));
    TEST_CHECK(near(accountTop(p, 1, false), 310));
    TEST_CHECK(near(p.capsule.right(), 1120));
  }
  {
    const AuthPlacement idle = placeAuth({.layout = AuthLayout::Minimal, .sw = 1280, .sh = 800, .scale = 1});
    TEST_CHECK(near(idle.clockY, 320) && near(idle.clockSize, 96));
    TEST_CHECK(near(idle.date.y, 424) && idle.dateSecondary);
    TEST_CHECK(near(idle.capsule.bottom(), 704));
    TEST_CHECK(!idle.account && !idle.chrome);
    TEST_CHECK(placeAuth({.layout = AuthLayout::Minimal, .sw = 1280, .sh = 800, .scale = 1, .pointerMoved = true}).chrome);
  }

  // Any ui_scale: the content above never runs into the account column; the column itself never moves.
  for (const float s : {1.0F, 1.5F, 2.0F}) {
    for (const bool reason : {false, true}) {
      const AuthPlacement p =
          placeAuth({.sw = 1280, .sh = 800, .scale = s, .media = true, .chips = true, .reasonCard = reason});
      TEST_CHECK(contentBottom(p) <= accountTop(p, s, reason));
      TEST_CHECK(!p.clock || p.date.y >= 40.0F * s);
      TEST_CHECK(near(p.capsule.y + p.capsule.h * 0.5F, 600));
    }
  }
  {
    // Short of room, the chips go before the media card; with less room, both go.
    const AuthPlacement mid = placeAuth({.sw = 1280, .sh = 840, .scale = 1.5F, .media = true, .chips = true});
    TEST_CHECK(!mid.media.empty() && mid.chips.empty());
    const AuthPlacement big = placeAuth({.sw = 1280, .sh = 800, .scale = 2, .media = true, .chips = true});
    TEST_CHECK(big.media.empty() && big.chips.empty() && !big.clock);
  }
  {
    // A ringing call takes room above the account like the reason card; its card ends 32 above the avatar.
    const float block = 32 + 16 + 48 + 16 + 40 + 16;
    const AuthPlacement p =
        placeAuth({.sw = 1280, .sh = 800, .scale = 1, .media = true, .chips = true, .callBlock = block});
    TEST_CHECK(near(p.cardBottom, accountTop(p, 1, false) - 32));
    TEST_CHECK(contentBottom(p) <= accountTop(p, 1, false) - block);
    const AuthPlacement minimal =
        placeAuth({.layout = AuthLayout::Minimal, .sw = 1280, .sh = 800, .scale = 1, .callBlock = block});
    TEST_CHECK(near(minimal.cardBottom, minimal.capsule.y - 32));
  }
  {
    // Split with no room beside the column falls back to Centered.
    const AuthPlacement p = placeAuth({.layout = AuthLayout::Split, .sw = 1024, .sh = 640, .scale = 1.5F, .cards = 3});
    TEST_CHECK(p.layout == AuthLayout::Centered);
  }
  TEST_CHECK(authLayoutFromName("split") == AuthLayout::Split);
  TEST_CHECK(authLayoutFromName("custom") == AuthLayout::Centered);
  // Greeting: 24 under the clock, centred, above the account column; the content moves up to make room.
  {
    const AuthPlacement p = placeAuth({.sw = 1280, .sh = 800, .scale = 1, .greeting = true});
    TEST_CHECK(near(p.greeting.y, p.clockY + p.clockSize + 24) && near(p.greeting.h, 96));
    TEST_CHECK(near(p.greeting.x + p.greeting.w * 0.5F, 640) && near(p.greeting.w, 600));
    TEST_CHECK(p.greeting.bottom() + 24 <= accountTop(p, 1, false) + 1);
    TEST_CHECK(p.clock);
  }
  {
    const AuthPlacement p =
        placeAuth({.sw = 1280, .sh = 800, .scale = 1, .media = true, .chips = true, .greeting = true});
    TEST_CHECK(!p.greeting.empty() && p.greeting.y > p.clockY);
    TEST_CHECK(p.media.empty() || p.greeting.bottom() <= p.media.y);
    TEST_CHECK(contentBottom(p) + 24 <= accountTop(p, 1, false) + 1);
  }
  {
    // A short screen drops the chips, row and card before the greeting.
    const AuthPlacement p =
        placeAuth({.sw = 1280, .sh = 600, .scale = 1, .media = true, .chips = true, .widgets = 3, .greeting = true});
    TEST_CHECK(!p.greeting.empty() && p.chips.empty());
    TEST_CHECK(p.greeting.bottom() + 24 <= accountTop(p, 1, false) + 1);
  }
  {
    const AuthPlacement p =
        placeAuth({.layout = AuthLayout::Glance, .sw = 1280, .sh = 800, .scale = 1, .cards = 2, .greeting = true});
    TEST_CHECK(near(p.greeting.x, 96) && p.greeting.y > p.clockY + p.clockSize);
    TEST_CHECK(p.cards.y >= p.greeting.bottom() + 24 - 1 && p.greeting.right() < p.sheet.x);
  }
  {
    const AuthPlacement p =
        placeAuth({.layout = AuthLayout::Split, .sw = 1440, .sh = 900, .scale = 1, .cards = 2, .greeting = true});
    TEST_CHECK(p.layout == AuthLayout::Split && near(p.greeting.x, 96) && p.cards.y >= p.greeting.bottom());
  }
  {
    const AuthPlacement p =
        placeAuth({.layout = AuthLayout::Minimal, .sw = 1280, .sh = 800, .scale = 1, .greeting = true});
    TEST_CHECK(p.greeting.y >= p.date.bottom() && p.greeting.bottom() + 24 <= p.capsule.y + 1);
  }
  {
    const AuthPlacement p = placeAuth({.sw = 1280, .sh = 800, .scale = 1});
    TEST_CHECK(p.greeting.empty());
    TEST_CHECK(p.logo.empty() && near(p.outputH, 800));
  }
  // Logo: 24 above the date, centred; it never moves the clock, shrinks to the free room, and hides under 64.
  {
    const AuthPlacement bare = placeAuth({.sw = 1920, .sh = 1200, .scale = 1, .greeting = true});
    const AuthPlacement p = placeAuth({.sw = 1920, .sh = 1200, .scale = 1, .greeting = true, .logo = true});
    TEST_CHECK(near(p.clockY, bare.clockY) && near(p.date.y, bare.date.y) && near(p.greeting.y, bare.greeting.y));
    TEST_CHECK(near(p.logo.w, 160) && near(p.logo.x + p.logo.w * 0.5F, 960) && near(p.logo.bottom() + 24, p.date.y));
  }
  {
    const AuthPlacement p = placeAuth({.sw = 1366, .sh = 768, .scale = 1, .logo = true});
    TEST_CHECK(near(p.logo.w, 84) && p.logo.y >= 56);
    // A clock that fills the space leaves no room.
    TEST_CHECK(placeAuth({.sw = 1366, .sh = 768, .scale = 1, .clockFill = true, .logo = true}).logo.empty());
    TEST_CHECK(placeAuth({.sw = 1280, .sh = 600, .scale = 1, .logo = true}).logo.empty());
  }
  {
    // Glance: the block moves down for it, and stays put where the cards need the room.
    const AuthPlacement p =
        placeAuth({.layout = AuthLayout::Glance, .sw = 1280, .sh = 800, .scale = 1, .cards = 2, .logo = true});
    TEST_CHECK(near(p.logo.x, 96) && p.logo.y >= 56 && near(p.logo.bottom() + 24, p.date.y));
    TEST_CHECK(p.cards.bottom() <= p.glanceHintY);
    const AuthPlacement full =
        placeAuth({.layout = AuthLayout::Glance, .sw = 1280, .sh = 800, .scale = 1, .cards = 6, .logo = true});
    TEST_CHECK(full.logo.empty() && near(full.date.y, 120));
  }
  {
    const AuthPlacement p =
        placeAuth({.layout = AuthLayout::Split, .sw = 1440, .sh = 900, .scale = 1, .cards = 2, .logo = true});
    TEST_CHECK(p.layout == AuthLayout::Split && near(p.logo.x, 96) && near(p.logo.bottom() + 24, p.date.y));
    // Logo, clock and row are centred as one.
    TEST_CHECK(near((p.logo.y + p.cards.bottom()) * 0.5F, 450));
  }
  {
    const AuthPlacement p = placeAuth({.layout = AuthLayout::Minimal, .sw = 1280, .sh = 800, .scale = 1, .logo = true});
    TEST_CHECK(near(p.logo.bottom() + 24, p.clockY) && near(p.logo.x + p.logo.w * 0.5F, 640));
  }
  // Dim: over any grey, light and dark ink hold 4.5:1 with no more black than that takes.
  for (const Color& ink : {rgba(1, 1, 1, 0.96F), rgba(1, 1, 1, 0.7F), rgba(0.08F, 0.08F, 0.09F, 0.92F)}) {
    for (int percent = 0; percent <= 100; ++percent) {
      const float grey = static_cast<float>(percent) / 100.0F;
      const AuthBackdropText text{.grey = grey, .ink = ink, .fill = {.a = 0.0F}};
      const float dim = authBackdropDim(0.2F, std::span{&text, 1});
      float least = 0.2F;
      while (least < 0.85F && contrast(grey * (1.0F - least), ink) < 4.5F) {
        least += 0.001F;
      }
      if (least < 0.85F) {
        TEST_CHECK(contrast(grey * (1.0F - dim), ink) >= 4.49F);
        TEST_CHECK(dim <= least + 0.01F);
      } else {
        // Dark ink on a dark place: no black helps it.
        TEST_CHECK(dim == 0.2F);
      }
    }
  }
  {
    const AuthPlacement p = placeAuth({.sw = 1920, .sh = 1080, .scale = 1});
    // A dim grey picture with one white block, in cells of 15 px.
    const auto screen = [](int left, int top, int right, int bottom) {
      LumaGrid grid{.columns = 128, .rows = 72, .cells = std::vector<std::uint8_t>(128UL * 72UL, 60)};
      for (int y = top; y < bottom; ++y) {
        std::fill_n(grid.cells.begin() + y * 128 + left, right - left, std::uint8_t{242});
      }
      return grid;
    };
    const auto dim = [&](const LumaGrid& grid, bool glass) {
      return authBackdropDim(0.2F, p, {.glassClock = glass, .status = true}, grid, 1920, 1080);
    };
    // Far from every text: the user's Dim and no more.
    TEST_CHECK(dim(screen(0, 0, 32, 72), false) == 0.2F);
    TEST_CHECK(dim(screen(96, 24, 128, 72), false) == 0.2F);
    // Under the name.
    TEST_CHECK(dim(screen(57, 49, 71, 52), false) > 0.5F);
    // Under the date and clock: white digits need black, glass digits and their dark date do not.
    TEST_CHECK(dim(screen(54, 15, 74, 24), false) > 0.5F);
    TEST_CHECK(dim(screen(54, 15, 74, 24), true) == 0.2F);
    // Under the hint line: it counts unlocked, and at rest only when it holds text.
    TEST_CHECK(dim(screen(53, 56, 75, 59), false) == 0.2F);
    for (const AuthDimSlots& slots : {AuthDimSlots{.unlocked = true}, AuthDimSlots{.restHint = true}}) {
      TEST_CHECK(authBackdropDim(0.2F, p, slots, screen(53, 56, 75, 59), 1920, 1080) > 0.5F);
    }
    TEST_CHECK(authBackdropDim(0.2F, p, {}, LumaGrid{}, 1920, 1080) == 0.2F);
  }
  // Picture: the clock stands where the picture has room for it, the field near the foot with the avatar in it.
  {
    const ClockSpot spot{
        .kind = ClockSpot::Kind::Behind, .x = 700, .y = 180, .size = 400, .dateX = 820, .dateY = 140, .dateGrey = 0.3F
    };
    AuthPlacementInput in{
        .layout = AuthLayout::Picture, .sw = 1280, .sh = 720, .scale = 1, .media = true, .chips = true
    };
    TEST_CHECK(!placeAuth(in).clock);
    in.spot = spot;
    const AuthPlacement p = placeAuth(in);
    TEST_CHECK(p.clock && p.columnRests && p.sheet.empty() && !p.chrome);
    TEST_CHECK(near(p.clockX, 700) && near(p.clockY, 180) && near(p.clockSize, 400));
    TEST_CHECK(near(p.date.x + p.date.w * 0.5F, 820) && near(p.date.y, 140) && !p.dateDark && p.dateHalo == 0.0F);
    TEST_CHECK(near(p.capsule.w, 312) && near(p.capsule.h, 48) && near(p.capsule.x + 156, 640));
    TEST_CHECK(near(p.capsule.y + 24, 720 * 0.815F));
    // What waits at rest stands where the field comes, and goes up from there.
    TEST_CHECK(!p.media.empty() && p.chips.bottom() < p.media.y && p.media.bottom() < p.sessionButton.y);
    TEST_CHECK(p.foot.y < p.capsule.y && near(p.foot.bottom(), 720));
    // The owner's message goes under the field, which moves up for it.
    in.ownerMessage = true;
    TEST_CHECK(near(p.capsule.y - placeAuth(in).capsule.y, 56));
    // Bright behind the date: dark ink, and no black for it.
    in.ownerMessage = in.media = in.chips = false;
    in.spot->dateGrey = 0.9F;
    const AuthPlacement bright = placeAuth(in);
    TEST_CHECK(bright.dateDark);
    const LumaGrid white{.columns = 2, .rows = 2, .cells = {250, 250, 250, 250}};
    TEST_CHECK(authBackdropDim(0.1F, bright, {.glassClock = true}, white, 1280, 720) == 0.1F);
    // Unlocking, the shade behind the column takes what its texts need, and the picture stays as it is.
    TEST_CHECK(authBackdropDim(0.1F, bright, {.unlocked = true, .glassClock = true}, white, 1280, 720) == 0.1F);
    const LumaGrid black{.columns = 2, .rows = 2, .cells = {8, 8, 8, 8}};
    TEST_CHECK(pictureFootShade(bright, black, 1280, 720, 1) == 0.45F);
    TEST_CHECK(pictureFootShade(bright, white, 1280, 720, 1) > 0.5F);
    // The field over the keyboard: a clock it would run into makes room.
    in.keyboardTop = 420;
    const AuthPlacement keys = placeAuth(in);
    TEST_CHECK(keys.capsule.bottom() < 420 && !keys.clock);
    in.spot->y = 20;
    in.spot->size = 200;
    TEST_CHECK(placeAuth(in).clock);
    // A reason card has its room under the digits.
    TEST_CHECK(pictureClockBand(720, 1, true).bottom < p.cardBottom - 68);
  }
  // The on-screen keyboard: every layout keeps the account column above it, and the corner buttons stay in the corner.
  for (const AuthLayout layout :
       {AuthLayout::Centered, AuthLayout::Glance, AuthLayout::Split, AuthLayout::Minimal, AuthLayout::Picture}) {
    for (const float s : {1.0F, 1.25F}) {
      AuthPlacementInput in{
          .layout = layout, .sw = 1440, .sh = 900, .scale = s, .cards = 2, .greeting = true, .logo = true
      };
      const AuthPlacement closed = placeAuth(in);
      in.keyboardTop = 900.0F - 8.0F - 280.0F * s;
      const AuthPlacement open = placeAuth(in);
      TEST_CHECK(!open.capsule.empty() && open.capsule.bottom() <= in.keyboardTop);
      TEST_CHECK(layout == AuthLayout::Picture || accountTop(open, s, false) >= 0.0F);
      TEST_CHECK(contentBottom(open) <= in.keyboardTop);
      TEST_CHECK(
          near(open.sessionButton.x, closed.sessionButton.x) && near(open.sessionButton.y, closed.sessionButton.y)
      );
      TEST_CHECK(near(open.outputH, 900));
    }
  }
  return 0;
}
