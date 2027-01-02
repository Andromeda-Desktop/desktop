#include "shell/auth/auth_layout.h"

#include "protocols/glass_role.h"
#include "shell/auth/lock_ink.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

  // Rulebook 9.15 values at scale 1.
  constexpr float kAvatar = 64.0F;
  constexpr float kNameLine = 20.0F;
  constexpr float kFootLine = 16.0F;
  constexpr float kCapsuleW = 240.0F;
  constexpr float kCapsuleH = 40.0F;
  // Avatar, g 12, name, g 16: the part of the column above the capsule.
  constexpr float kAccountHead = kAvatar + 12.0F + kNameLine + 16.0F;
  // Capsule, g 12, hint line: the hint keeps its line when empty, so the column never moves.
  constexpr float kAccountFoot = kCapsuleH + 12.0F + kFootLine;
  constexpr float kDateLine = 20.0F;
  constexpr const float& kDateGap = Tokens::spaceP8;
  constexpr float kCardH = 64.0F;
  constexpr const float& kCardGap = Tokens::spaceP8;
  constexpr float kChipH = 24.0F;
  constexpr float kWidgetW = 112.0F;
  constexpr float kWidgetH = 56.0F;
  constexpr float kEdge = 96.0F;
  // Reason card (lock from phone): 32 above the avatar, p 16, title-3 line + footnote line.
  constexpr float kReasonCard = 32.0F + 16.0F * 2.0F + kNameLine + kFootLine;
  // Smallest gap between the content above and the account column (Centered).
  constexpr const float& kMinGap = Tokens::spaceP24;
  // Top of the clock block may not go above the status island (top 8, h 32) plus 16.
  constexpr float kMinTop = 8.0F + 32.0F + 16.0F;
  // Split: estimated "00:00" width per font pixel (tabular figures, light weight).
  constexpr float kClockWidthPerSize = 3.0F;
  // Split: the hint and owner message may be 320 wide around the column centre.
  constexpr float kColumnTextHalf = 160.0F;
  // Greeting box under the clock: its text shrinks to fit the width.
  constexpr float kGreetingW = 600.0F;
  constexpr float kGreetingH = 96.0F;
  constexpr const float& kGreetingGap = Tokens::spaceP24;
  // Logo above the clock block: a share of the output's height, within these sizes. Smaller than the least, it hides.
  constexpr float kLogoShare = 0.134F;
  constexpr float kLogoMax = 160.0F;
  constexpr float kLogoMin = 64.0F;
  constexpr const float& kLogoGap = Tokens::spaceP24;

  float snap(float v) { return std::round(v); }

  // Height the greeting takes under the clock block, gap included.
  float greetingRoom(const AuthPlacementInput& in, float s) {
    return in.greeting ? (kGreetingGap + kGreetingH) * s : 0.0F;
  }

  // The logo's size where `room` (scaled px) is free for it, the gap under it not counted; 0 = no logo.
  float logoSize(const AuthPlacementInput& in, float room, float s) {
    const float size = std::floor(std::min({kLogoMax * s, in.sh * kLogoShare, room}));
    return in.logo && size >= kLogoMin * s ? size : 0.0F;
  }

  // Puts the logo above `top`, the top of the clock block, where it fits under the status island.
  void placeLogo(AuthPlacement& p, const AuthPlacementInput& in, float top, float s) {
    const float size = logoSize(in, top - (kLogoGap + kMinTop) * s, s);
    if (size > 0.0F) {
      const float x = p.clockCentred ? p.clockX - size * 0.5F : p.clockX;
      p.logo = {snap(x), snap(top - kLogoGap * s - size), size, size};
    }
  }

  void sizeClock(AuthPlacement& p, const AuthPlacementInput& in, float layoutSize, float s) {
    p.clockSize = (in.clockSize > 0.0F ? in.clockSize : layoutSize) * s;
    p.clockLines = std::max(1, in.clockLines);
  }

  // Fill: the largest clock (scaled px) whose block fits `height` and whose widest line fits `width`; never smaller
  // than the size sizeClock chose.
  void fillClock(AuthPlacement& p, const AuthPlacementInput& in, float height, float width) {
    if (!in.clockFill) {
      return;
    }
    // A two-digit stacked line is about 1.4 sizes wide; "00:00" about kClockWidthPerSize.
    const float perSize = p.clockLines > 1 ? 1.4F : kClockWidthPerSize;
    const float fit = std::min(height / static_cast<float>(p.clockLines), width / perSize);
    // Floor: a rounded-up size would cross the limit it was fitted to.
    p.clockSize = std::max(p.clockSize, std::floor(fit));
  }

  AuthRect rect(float x, float y, float w, float h) { return {snap(x), snap(y), snap(w), snap(h)}; }

  float stackHeight(int count, float item, float gap) {
    return count <= 0 ? 0.0F : static_cast<float>(count) * item + static_cast<float>(count - 1) * gap;
  }

  void placeChrome(AuthPlacement& p, const AuthPlacementInput& in, float s) {
    p.sessionButton = rect(in.sw - (24.0F + 40.0F) * s, in.sh - (24.0F + 40.0F) * s, 40.0F * s, 40.0F * s);
  }

  // Room the reason or call card takes above the account column, gap included.
  float aboveAccount(const AuthPlacementInput& in) {
    return in.callBlock > 0.0F ? in.callBlock : in.reasonCard ? kReasonCard : 0.0F;
  }

  void placeCardBottom(AuthPlacement& p, float s) {
    p.cardBottom = p.capsule.y - (p.account ? kAccountHead : 0.0F) * s - 32.0F * s;
  }

  AuthPlacement placeCentered(const AuthPlacementInput& in, float s) {
    AuthPlacement p;
    p.layout = AuthLayout::Centered;
    const float cx = in.sw * 0.5F;
    p.columnCx = cx;
    // Centred on 3/4 of the height; over the on-screen keyboard the whole column sits at its edge instead, which leaves
    // the clock the most room.
    const float capsuleY =
        in.keyboardTop > 0.0F ? in.sh - (kMinGap + kAccountFoot) * s : in.sh * 0.75F - kCapsuleH * 0.5F * s;
    p.capsule = rect(cx - kCapsuleW * 0.5F * s, capsuleY, kCapsuleW * s, kCapsuleH * s);
    const float accountTop = p.capsule.y - (kAccountHead + aboveAccount(in)) * s;

    sizeClock(p, in, 80.0F, s);
    {
      float slots = 0.0F;
      slots += in.widgets > 0 ? (20.0F + kWidgetH) * s : 0.0F;
      slots += in.media ? (20.0F + kCardH) * s : 0.0F;
      slots += in.chips ? (20.0F + kChipH) * s : 0.0F;
      slots += greetingRoom(in, s);
      const float top = (kMinTop + kDateLine + kDateGap) * s;
      fillClock(p, in, accountTop - kMinGap * s - top - slots, in.sw - 2.0F * kEdge * s);
    }
    p.clockX = cx;
    bool widgets = in.widgets > 0;
    bool media = in.media;
    bool chips = in.chips;
    bool greeting = in.greeting;
    // The account column is fixed; the content above yields: it moves up, then drops the chips, the row, the card and
    // last the greeting.
    for (;;) {
      float top = snap(in.sh * 0.25F);
      float h = p.clockHeight();
      if (greeting) {
        h += (kGreetingGap + kGreetingH) * s;
      }
      if (widgets) {
        h += (20.0F + kWidgetH) * s;
      }
      // Each slot after the first sits 16 below the one before (the placement below).
      if (media) {
        h += ((widgets ? Tokens::spaceP16 : 20.0F) + kCardH) * s;
      }
      if (chips) {
        h += ((media || widgets ? Tokens::spaceP16 : 20.0F) + kChipH) * s;
      }
      const float limit = accountTop - kMinGap * s;
      if (top + h > limit) {
        top = std::max((kMinTop + kDateLine + kDateGap) * s, limit - h);
      }
      if (top + h <= limit || (!widgets && !media && !chips && !greeting)) {
        p.clockY = snap(top);
        p.clock = top + h <= limit;
        break;
      }
      (chips ? chips : widgets ? widgets : media ? media : greeting) = false;
    }
    p.date = rect(0.0F, p.clockY - (kDateGap + kDateLine) * s, in.sw, kDateLine * s);
    placeLogo(p, in, p.date.y, s);
    float y = p.clockY + p.clockHeight();
    if (greeting) {
      const float w = std::min(kGreetingW * s, in.sw - 2.0F * kEdge * s);
      p.greeting = rect(cx - w * 0.5F, y + kGreetingGap * s, w, kGreetingH * s);
      y = p.greeting.bottom();
    }
    // Concept C .o-ltop: clock, widgets, media card and chips one column, 16 apart.
    const float gap = Tokens::spaceP16;
    if (widgets) {
      const float w = stackHeight(in.widgets, kWidgetW, kCardGap) * s;
      p.widgets = rect(cx - w * 0.5F, y + gap * s, w, kWidgetH * s);
      y = p.widgets.bottom();
    }
    if (media) {
      p.media = rect(cx - 180.0F * s, y + gap * s, 360.0F * s, kCardH * s);
      y = p.media.bottom();
    }
    if (chips) {
      p.chips = rect(cx - 180.0F * s, y + gap * s, 360.0F * s, kChipH * s);
    }
    placeChrome(p, in, s);
    placeCardBottom(p, s);
    return p;
  }

  AuthPlacement placeGlance(const AuthPlacementInput& in, float s) {
    AuthPlacement p;
    p.layout = AuthLayout::Glance;
    const float cx = in.sw * 0.5F;
    p.clockCentred = false;
    p.clockX = snap(kEdge * s);
    sizeClock(p, in, 80.0F, s);
    // Top 120; the logo pushes the block down to make its room, unless the card column would then reach the hint.
    float dateTop = 120.0F * s;
    if (const float size = logoSize(in, in.sh, s); size > 0.0F) {
      const float moved = (kMinTop + kLogoGap) * s + size;
      const float cardsBottom = moved
          + (kDateLine + kDateGap) * s
          + p.clockHeight()
          + greetingRoom(in, s)
          + (24.0F + stackHeight(in.cards, kCardH, kCardGap)) * s;
      if (cardsBottom <= in.sh - (72.0F + kFootLine + 24.0F) * s) {
        dateTop = std::max(dateTop, moved);
      }
    }
    fillClock(
        p, in, in.sh * 0.5F - dateTop - (kDateLine + kDateGap) * s - greetingRoom(in, s),
        cx - 180.0F * s - kMinGap * s - kEdge * s
    );
    p.date = rect(kEdge * s, dateTop, 400.0F * s, kDateLine * s);
    placeLogo(p, in, p.date.y, s);
    p.clockY = p.date.bottom() + snap(kDateGap * s);
    float blockBottom = p.clockY + p.clockHeight();
    if (in.greeting) {
      const float w = std::min(kGreetingW * s, cx - (180.0F + kMinGap + kEdge) * s);
      p.greeting = rect(kEdge * s, blockBottom + kGreetingGap * s, w, kGreetingH * s);
      blockBottom = p.greeting.bottom();
    }
    if (in.cards > 0) {
      // 252 for the default clock; a taller clock (or the greeting) pushes the column down to 24 below it.
      p.cards = rect(
          kEdge * s, std::max(252.0F * s, blockBottom + 24.0F * s), 400.0F * s,
          stackHeight(in.cards, kCardH, kCardGap) * s
      );
    }
    // Sheet: p 32 / 24 / 24 around the column; the capsule keeps its place in the column.
    const float sheetH = (32.0F + kAccountHead + kAccountFoot + 24.0F) * s;
    p.sheet = rect(cx - 180.0F * s, in.sh * 0.5F - sheetH * 0.5F, 360.0F * s, sheetH);
    p.columnCx = cx;
    p.capsule = rect(cx - kCapsuleW * 0.5F * s, p.sheet.y + (32.0F + kAccountHead) * s, kCapsuleW * s, kCapsuleH * s);
    p.glanceHintY = snap(in.sh - (72.0F + kFootLine) * s);
    placeChrome(p, in, s);
    placeCardBottom(p, s);
    return p;
  }

  AuthPlacement placeSplit(const AuthPlacementInput& in, float s) {
    AuthPlacement p;
    p.layout = AuthLayout::Split;
    p.clockCentred = false;
    p.clockX = snap(kEdge * s);
    sizeClock(p, in, 96.0F, s);
    fillClock(
        p, in, in.sh * 0.6F - greetingRoom(in, s),
        in.sw - (160.0F + kCapsuleW * 0.5F + kColumnTextHalf + kMinGap + kEdge) * s
    );
    const float rowH = in.cards > 0 ? (24.0F + kWidgetH) * s : 0.0F;
    const float blockH = (kDateLine + kDateGap) * s + p.clockHeight() + greetingRoom(in, s) + rowH;
    // The logo is part of the centred block, where the whole of it fits.
    const float logo = logoSize(in, in.sh - blockH - (kLogoGap + 2.0F * kMinTop) * s, s);
    const float logoRoom = logo > 0.0F ? logo + kLogoGap * s : 0.0F;
    const float blockTop = snap(in.sh * 0.5F - (blockH + logoRoom) * 0.5F + logoRoom);
    p.date = rect(kEdge * s, blockTop, 400.0F * s, kDateLine * s);
    if (logo > 0.0F) {
      placeLogo(p, in, p.date.y, s);
    }
    p.clockY = p.date.bottom() + snap(kDateGap * s);
    float blockBottom = p.clockY + p.clockHeight();
    if (in.greeting) {
      const float w =
          std::min(kGreetingW * s, in.sw - (160.0F + kCapsuleW * 0.5F + kColumnTextHalf + kMinGap + kEdge) * s);
      p.greeting = rect(kEdge * s, blockBottom + kGreetingGap * s, w, kGreetingH * s);
      blockBottom = p.greeting.bottom();
    }
    if (in.cards > 0) {
      p.cards = rect(kEdge * s, blockBottom + 24.0F * s, stackHeight(in.cards, kWidgetW, kCardGap) * s, kWidgetH * s);
    }
    p.capsule = rect(in.sw - (160.0F + kCapsuleW) * s, 0.0F, kCapsuleW * s, kCapsuleH * s);
    p.columnCx = p.capsule.x + p.capsule.w * 0.5F;
    const float columnTop = snap(in.sh * 0.5F - (kAccountHead + kAccountFoot) * s * 0.5F);
    p.capsule.y = columnTop + snap(kAccountHead * s);

    const float leftRight =
        std::max({p.clockX + kClockWidthPerSize * p.clockSize, p.cards.right(), p.greeting.right()});
    const bool cardFits = columnTop - aboveAccount(in) * s >= kMinTop * s;
    if (leftRight + kMinGap * s > p.columnCx - kColumnTextHalf * s || !cardFits) {
      return placeCentered(in, s);
    }
    placeChrome(p, in, s);
    placeCardBottom(p, s);
    return p;
  }

  AuthPlacement placeMinimal(const AuthPlacementInput& in, float s) {
    AuthPlacement p;
    p.layout = AuthLayout::Minimal;
    const float cx = in.sw * 0.5F;
    p.clockX = cx;
    sizeClock(p, in, 96.0F, s);
    p.capsule = rect(
        cx - kCapsuleW * 0.5F * s, in.sh - (in.keyboardTop > 0.0F ? kMinGap + kAccountFoot : 96.0F + kCapsuleH) * s,
        kCapsuleW * s, kCapsuleH * s
    );
    fillClock(
        p, in, p.capsule.y - (kMinGap + aboveAccount(in) + kMinTop + kDateGap + kDateLine) * s - greetingRoom(in, s),
        in.sw - 2.0F * kEdge * s
    );
    // Top at 2/5; a tall clock (stacked, XL) moves up so the date (or the greeting under it) stays 24 above the
    // capsule.
    const float blockH = p.clockHeight() + (kDateGap + kDateLine) * s + greetingRoom(in, s);
    const float limit = p.capsule.y - (kMinGap + aboveAccount(in)) * s - blockH;
    p.clockY = snap(std::max(kMinTop * s, std::min(in.sh * 0.4F, limit)));
    placeLogo(p, in, p.clockY, s);
    p.date = rect(0.0F, p.clockY + p.clockHeight() + kDateGap * s, in.sw, kDateLine * s);
    if (in.greeting) {
      const float w = std::min(kGreetingW * s, in.sw - 2.0F * kEdge * s);
      p.greeting = rect(cx - w * 0.5F, p.date.bottom() + kGreetingGap * s, w, kGreetingH * s);
    }
    p.dateSecondary = true;
    p.account = false;
    p.columnCx = cx;
    p.chrome = in.pointerMoved;
    placeChrome(p, in, s);
    placeCardBottom(p, s);
    return p;
  }

  // Picture: the time stands where the picture has room for it (clockSpot); the field comes over the picture's foot, in
  // the same glass, with the avatar in it.
  constexpr float kFieldW = 312.0F;
  constexpr float kFieldH = 48.0F;
  constexpr float kFieldCentre = 0.815F;
  constexpr float kFieldHead = 12.0F + kNameLine;
  constexpr float kOwnerRoom = 56.0F;
  // White text over a brighter part of the picture than this would need it darkened; dark text reads as it is.
  constexpr float kDarkDateFrom = 0.7F;

  AuthPlacement placePicture(const AuthPlacementInput& in, float s) {
    AuthPlacement p;
    p.layout = AuthLayout::Picture;
    p.columnRests = true;
    const float cx = in.sw * 0.5F;
    p.columnCx = cx;
    const float capsuleY = in.keyboardTop > 0.0F
        ? in.sh - (kMinGap + kFieldH + 12.0F + kFootLine) * s
        : in.sh * kFieldCentre - (kFieldH * 0.5F + (in.ownerMessage ? kOwnerRoom : 0.0F)) * s;
    p.capsule = rect(cx - kFieldW * 0.5F * s, capsuleY, kFieldW * s, kFieldH * s);
    p.cardBottom = p.capsule.y - (kFieldHead + 16.0F) * s;
    p.field = {
        p.capsule.x, p.capsule.y - kFieldHead * s, p.capsule.w, p.capsule.h + (kFieldHead + 12.0F + kFootLine) * s
    };

    p.clockLines = std::max(1, in.clockLines);
    p.clock = in.spot && in.spot->kind != ClockSpot::Kind::None;
    if (p.clock) {
      const ClockSpot& spot = *in.spot;
      p.clockX = spot.x;
      p.clockY = spot.y;
      p.clockSize = spot.size;
      const float dateW = std::min(in.sw, 400.0F * s);
      p.date = rect(spot.dateX - dateW * 0.5F, spot.dateY, dateW, Tokens::typeTitle2.line * s);
      p.dateDark = spot.dateGrey > kDarkDateFrom;
      p.dateHalo = p.dateDark ? 0.0F : std::clamp((spot.dateDetail - 0.04F) * 5.0F, 0.0F, 0.5F);
      // The keyboard moves the field up; a clock that it would run into makes room.
      p.clock = in.keyboardTop <= 0.0F || p.clockY + p.clockHeight() + kMinGap * s <= p.capsule.y - kFieldHead * s;
      if (spot.kind != ClockSpot::Kind::Behind && spot.dateY < spot.y) {
        placeLogo(p, in, p.date.y, s);
      }
    }
    if (in.keyboardTop <= 0.0F) {
      // At rest, where the field comes.
      float bottom = p.capsule.y + (kFieldH * 0.5F + kCardH * 0.5F) * s;
      if (in.media) {
        p.media = rect(cx - 180.0F * s, bottom - kCardH * s, 360.0F * s, kCardH * s);
        bottom = p.media.y - Tokens::spaceP16 * s;
      }
      if (in.chips) {
        p.chips = rect(cx - 180.0F * s, bottom - kChipH * s, 360.0F * s, kChipH * s);
        bottom = p.chips.y - Tokens::spaceP16 * s;
      }
      if (in.greeting) {
        const float w = std::min(kGreetingW * s, in.sw - 2.0F * kEdge * s);
        const float h = std::min(kGreetingH * s, bottom - pictureClockBand(in.sh, s, false).bottom);
        if (h >= 40.0F * s) {
          p.greeting = rect(cx - w * 0.5F, bottom - h, w, h);
        }
      }
    }
    const float footTop = p.capsule.y - (kFieldHead + 120.0F) * s;
    p.foot = {0.0F, snap(footTop), in.sw, in.sh - snap(footTop)};
    p.footShade = 0.45F;
    placeChrome(p, in, s);
    return p;
  }

  constexpr float kTextContrast = 4.5F;
  constexpr float kMaxDim = 0.85F;

  float greyOf(const Color& color) { return greyOfLuminance(relativeLuminance(color)); }

  float luminanceOfGrey(float grey) { return relativeLuminance(rgba(grey, grey, grey)); }

  // The dim, the fill and the ink blend over the encoded picture, as the GPU draws them.
  bool holds(const AuthBackdropText& text, float dim) {
    const float behind = std::lerp(text.grey * (1.0F - dim), greyOf(text.fill), text.fill.a);
    const float ink = luminanceOfGrey(std::lerp(behind, greyOf(text.ink), text.ink.a)) + 0.05F;
    const float back = luminanceOfGrey(behind) + 0.05F;
    const float needed = text.contrast > 0.0F ? text.contrast : kTextContrast;
    return std::max(ink, back) >= needed * std::min(ink, back);
  }

  // The cells of `screen` under `area` on an sw x sh output.
  std::vector<std::uint8_t> cellsUnder(const LumaGrid& screen, const AuthRect& area, float sw, float sh) {
    const auto [left, top, right, bottom] = authCellsUnder(screen, area, sw, sh);
    std::vector<std::uint8_t> cells;
    for (int y = top; y < bottom; ++y) {
      const auto row = screen.cells.begin() + static_cast<std::ptrdiff_t>(y) * screen.columns;
      cells.insert(cells.end(), row + left, row + right);
    }
    return cells;
  }

  // What the compositor's probe reports over `area` of the dimmed picture: mean linear luminance to the power 1 / 2.2.
  float probeMean(const LumaGrid& screen, const AuthRect& area, float sw, float sh, float dim) {
    const std::vector<std::uint8_t> cells = cellsUnder(screen, area, sw, sh);
    float sum = 0.0F;
    for (const std::uint8_t cell : cells) {
      sum += luminanceOfGrey(static_cast<float>(cell) / 255.0F * (1.0F - dim));
    }
    return std::pow(sum / static_cast<float>(cells.size()), 1.0F / 2.2F);
  }

} // namespace

AuthCells authCellsUnder(const LumaGrid& screen, const AuthRect& area, float sw, float sh) {
  const auto span = [](float from, float to, float size, int count) {
    const float cell = static_cast<float>(count) / size;
    const int first = std::clamp(static_cast<int>(std::floor(from * cell)), 0, count - 1);
    return std::pair{first, std::clamp(static_cast<int>(std::ceil(to * cell)), first + 1, count)};
  };
  const auto [left, right] = span(area.x, area.right(), sw, screen.columns);
  const auto [top, bottom] = span(area.y, area.bottom(), sh, screen.rows);
  return {.left = left, .top = top, .right = right, .bottom = bottom};
}

float authBackdropGrey(const LumaGrid& screen, const AuthRect& area, float sw, float sh, std::size_t tenths) {
  std::vector<std::uint8_t> cells = cellsUnder(screen, area, sw, sh);
  const auto at = cells.begin() + static_cast<std::ptrdiff_t>((cells.size() - 1) * tenths / 10);
  std::ranges::nth_element(cells, at);
  return static_cast<float>(*at) / 255.0F;
}

bool authBackdropHolds(const AuthBackdropText& text) noexcept { return holds(text, 0.0F); }

float authBackdropDim(float dim, std::span<const AuthBackdropText> texts) noexcept {
  for (const AuthBackdropText& text : texts) {
    // Black only takes the backdrop away from light ink.
    if (holds(text, dim) || greyOf(text.ink) < 0.5F) {
      continue;
    }
    float low = dim;
    float high = std::max(dim, kMaxDim);
    if (holds(text, high)) {
      for (int step = 0; step < 16; ++step) {
        const float middle = (low + high) * 0.5F;
        (holds(text, middle) ? high : low) = middle;
      }
    }
    dim = high;
  }
  return dim;
}

float authBackdropDim(
    float dim, const AuthPlacement& place, const AuthDimSlots& slots, const LumaGrid& screen, float sw, float sh
) {
  if (screen.empty() || sw <= 0.0F || sh <= 0.0F) {
    return dim;
  }
  const float s = slots.scale;
  std::vector<AuthBackdropText> texts;
  const auto add = [&](const AuthRect& area, const Color& ink, const Color& fill = Color{.a = 0.0F}) {
    if (!area.empty()) {
      texts.push_back({.grey = authBackdropGrey(screen, area, sw, sh), .ink = ink, .fill = fill});
    }
  };
  const auto lineX = [&](float width) { return place.clockCentred ? place.clockX - width * 0.5F : place.clockX; };
  const bool sheet = !place.sheet.empty();
  const bool column = (!sheet && !place.columnRests) || slots.unlocked;
  const bool glance = !sheet || !slots.unlocked;
  const bool rest = glance && (!place.columnRests || !slots.unlocked);

  const float clockW = kClockWidthPerSize * place.clockSize;
  const AuthRect clock{lineX(clockW), place.clockY, clockW, place.clockHeight()};
  if (glance) {
    if (place.clock && !slots.glassClock) {
      add(clock, lock_ink::ink1());
    }
  }
  if (rest) {
    if (slots.greeting) {
      add(place.greeting, lock_ink::ink1());
    }
    add(place.widgets, lock_ink::ink2(), lock_ink::glass());
    add(place.media, lock_ink::ink2(), lock_ink::glass());
    add(place.chips, lock_ink::ink2(), lock_ink::well());
    add(place.cards, lock_ink::ink2(), lock_ink::glass());
    if (sheet) {
      add({sw * 0.5F - kColumnTextHalf * s, place.glanceHintY, 2.0F * kColumnTextHalf * s, kFootLine * s},
          lock_ink::ink2());
    }
  }
  // The Picture layout's column has its own shade (pictureFootShade).
  if (column && !place.columnRests) {
    const Color under = sheet ? lock_ink::glassThick() : Color{.a = 0.0F};
    const float cx = place.columnCx;
    const float top = place.capsule.y;
    if (place.account) {
      add({cx - 100.0F * s, top - (16.0F + kNameLine) * s, 200.0F * s, kNameLine * s}, lock_ink::ink1(), under);
    }
    add(place.capsule, lock_ink::ink1(), sheet ? under : lock_ink::glass());
    const float hintY = place.capsule.bottom() + 12.0F * s;
    const float textW = 2.0F * kColumnTextHalf * s;
    if (slots.unlocked || slots.restHint) {
      add({cx - textW * 0.5F, hintY, textW, 2.0F * kFootLine * s}, lock_ink::ink2(), under);
    }
    if (slots.ownerMessage) {
      add({cx - textW * 0.5F, hintY + (kFootLine + 24.0F) * s, textW, 2.0F * kFootLine * s}, lock_ink::ink2(), under);
    }
    if (slots.reasonCard) {
      add({cx - 180.0F * s, top - (kAccountHead + kReasonCard) * s, 360.0F * s, (kReasonCard - 32.0F) * s},
          lock_ink::ink2(), lock_ink::glassThick());
    }
    if (slots.callCard > 0.0F) {
      add({cx - 180.0F * s, place.cardBottom - slots.callCard * s, 360.0F * s, slots.callCard * s}, lock_ink::ink2(),
          lock_ink::glassThick());
    }
  }
  if (slots.status) {
    add({sw - (8.0F + 160.0F) * s, 8.0F * s, 160.0F * s, 32.0F * s}, lock_ink::ink1(), lock_ink::glass());
  }
  if (slots.anywhere) {
    add({0.0F, 0.0F, sw, sh}, lock_ink::ink1());
  }
  float result = authBackdropDim(dim, texts);
  // Dark ink is only beside glass: solid and tinted digits are light, and the picture is dimmed for them.
  if (!glance || !place.clock || (place.dateDark && slots.glassClock)) {
    return result;
  }
  // The glass is picked from the picture as dimmed for the rest. Dark glass puts dark ink on the date, which no black
  // helps; a white date only darkens the picture further, so the glass stays light.
  if (slots.glassClock
      && glass::nextClockGlass(
             glass::Ink::Black, probeMean(screen, clock, sw, sh, result), glass::recipe(glass::Role::Clock, {})
         ) == glass::Ink::White) {
    return result;
  }
  const float dateW = 240.0F * s;
  const float dateX = place.clockCentred ? place.date.x + (place.date.w - dateW) * 0.5F : place.date.x;
  texts.clear();
  add({dateX, place.date.y, dateW, place.date.h}, place.dateSecondary ? lock_ink::ink2() : lock_ink::ink1());
  return authBackdropDim(result, texts);
}

AuthLayout authLayoutFromName(std::string_view name) noexcept {
  if (name == "glance") {
    return AuthLayout::Glance;
  }
  if (name == "split") {
    return AuthLayout::Split;
  }
  if (name == "minimal") {
    return AuthLayout::Minimal;
  }
  if (name == "picture") {
    return AuthLayout::Picture;
  }
  return AuthLayout::Centered;
}

AuthPlacement placeAuth(const AuthPlacementInput& full) noexcept {
  const float s = std::max(0.1F, full.scale);
  const bool keyboard = full.keyboardTop > 0.0F && full.keyboardTop < full.sh;
  // With the on-screen keyboard open, each layout places its parts on the screen above it.
  AuthPlacementInput in = full;
  if (keyboard) {
    in.sh = full.keyboardTop;
  }
  AuthPlacement p = in.layout == AuthLayout::Glance ? placeGlance(in, s)
      : in.layout == AuthLayout::Split              ? placeSplit(in, s)
      : in.layout == AuthLayout::Minimal            ? placeMinimal(in, s)
      : in.layout == AuthLayout::Picture            ? placePicture(in, s)
                                                    : placeCentered(in, s);
  p.outputH = full.sh;
  if (p.foot.h > 0.0F) {
    p.foot.h = full.sh - p.foot.y; // beside the on-screen keyboard too
  }
  p.keyboardTop = full.keyboardTop;
  if (keyboard) {
    placeChrome(p, full, s);
  }
  return p;
}

AuthRect accountArea(const AuthPlacement& place, float scale) noexcept {
  if (!place.sheet.empty()) {
    return place.sheet;
  }
  if (!place.field.empty()) {
    return place.field;
  }
  const float s = std::max(0.1F, scale);
  const float head = place.account ? kAccountHead * s : 0.0F;
  const float half = std::max(place.capsule.w * 0.5F, kColumnTextHalf * s);
  return {place.columnCx - half, place.capsule.y - head, 2.0F * half, head + kAccountFoot * s};
}

float pictureFootShade(
    const AuthPlacement& place, const LumaGrid& screen, float sw, float sh, float scale
) noexcept {
  constexpr float kLeast = 0.45F;
  if (screen.empty() || sw <= 0.0F || sh <= 0.0F) {
    return kLeast;
  }
  const float s = std::max(0.1F, scale);
  const float cx = place.columnCx;
  const float textW = 2.0F * kColumnTextHalf * s;
  std::vector<AuthBackdropText> texts;
  const auto add = [&](const AuthRect& area, const Color& ink, const Color& fill = Color{.a = 0.0F}) {
    texts.push_back({.grey = authBackdropGrey(screen, area, sw, sh), .ink = ink, .fill = fill});
  };
  add({cx - 100.0F * s, place.capsule.y - kFieldHead * s, 200.0F * s, kNameLine * s}, lock_ink::ink1());
  add(place.capsule, lock_ink::ink1(), lock_ink::fill3());
  // The hint's two lines and the owner's message.
  const float foot = place.capsule.bottom() + 12.0F * s;
  add({cx - textW * 0.5F, foot, textW, (4.0F * kFootLine + 8.0F) * s}, lock_ink::ink2());
  // The row along the foot (AuthChrome): people and session at its start, battery and power at its end.
  const float rowTop = sh - 58.0F * s;
  add({0.0F, rowTop, sw * 0.3F, 40.0F * s}, lock_ink::ink1());
  add({sw * 0.7F, rowTop, sw * 0.3F, 40.0F * s}, lock_ink::ink1());
  return authBackdropDim(kLeast, texts);
}

AuthClockBand pictureClockBand(float sh, float scale, bool reasonCard) noexcept {
  const float s = std::max(0.1F, scale);
  const float fieldTop = sh * kFieldCentre - (kFieldH * 0.5F + kFieldHead) * s;
  const float bottom = reasonCard ? fieldTop - (16.0F + kReasonCard - 32.0F + kMinGap) * s : fieldTop - kMinGap * s;
  const float top = std::max(sh * 0.1F, (kMinTop + kDateGap + Tokens::typeTitle2.line) * s);
  return {.top = top, .bottom = std::max(top, std::min(sh * 0.7F, bottom))};
}
