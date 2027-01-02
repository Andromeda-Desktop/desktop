#pragma once

#include "render/core/color.h"
#include "render/core/image_file_loader.h"
#include "shell/auth/clock_spot.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string_view>

// Rulebook 9.15 layouts: where the clock block, the card slots, the auth column and the chrome go on one output.
// Values are logical pixels; sw / sh = output size, scale = accessibility.ui_scale.
enum class AuthLayout { Centered, Glance, Split, Minimal, Picture };

// Unknown names = Centered (the default layout).
[[nodiscard]] AuthLayout authLayoutFromName(std::string_view name) noexcept;

struct AuthRect {
  float x = 0.0F;
  float y = 0.0F;
  float w = 0.0F;
  float h = 0.0F;
  [[nodiscard]] bool empty() const noexcept { return w <= 0.0F || h <= 0.0F; }
  [[nodiscard]] float bottom() const noexcept { return y + h; }
  [[nodiscard]] float right() const noexcept { return x + w; }
  [[nodiscard]] bool contains(float px, float py) const noexcept { return px >= x && px < x + w && py >= y && py < y + h; }
  [[nodiscard]] bool meets(const AuthRect& other) const noexcept {
    return !empty() && !other.empty() && x < other.right() && right() > other.x && y < other.bottom() && bottom() > other.y;
  }
  bool operator==(const AuthRect&) const = default;
};

struct AuthPlacementInput {
  AuthLayout layout = AuthLayout::Centered;
  float sw = 0.0F;
  float sh = 0.0F;
  float scale = 1.0F;
  // Slot content present (rulebook 9.15 cards); an empty slot takes no room.
  bool media = false;
  bool chips = false;
  // Glance card column and Split widget row: number of entries.
  int cards = 0;
  // Centered widget row (lockscreen.widgets): number of widgets, 0 = no row.
  int widgets = 0;
  // lockscreen.clock_size at scale 1 (64 / 80 / 96 / 120); 0 = the layout's own size. Lines: 2 or 3 for stacked
  // and word styles.
  float clockSize = 0.0F;
  int clockLines = 1;
  // lockscreen.clock_size = "fill": the clock takes the largest size the layout's free room allows (wins over
  // clockSize).
  bool clockFill = false;
  // Minimal: the island and session button show only after the pointer moves.
  bool pointerMoved = false;
  // Greeting line (lockscreen.greeting) under the clock; it yields last, after the chips, row and card.
  bool greeting = false;
  // The Andromeda logo (lockscreen.logo) above the clock block; it takes only room that is free.
  bool logo = false;
  // Lock from phone: the reason card sits 32 above the avatar and takes room from the content above.
  bool reasonCard = false;
  // A ringing phone call: its card (block height at scale 1, gap included) replaces the reason card above the account.
  float callBlock = 0.0F;
  // Top edge of the open on-screen keyboard; 0 = closed. Everything but the chrome stays above it.
  float keyboardTop = 0.0F;
  // Picture: where the time goes in the picture (clockSpot); none = not known yet, and no clock shows.
  std::optional<ClockSpot> spot;
  // Picture: the owner's message stands under the field and moves it up.
  bool ownerMessage = false;
};

struct AuthPlacement {
  AuthLayout layout = AuthLayout::Centered;
  // The output's height (AuthPlacementInput::sh).
  float outputH = 0.0F;
  // Top edge of the open on-screen keyboard; 0 = closed.
  float keyboardTop = 0.0F;
  // False when even the bare clock would run into the account column (Centered at a large ui_scale).
  bool clock = true;
  // Clock block. Centered, Minimal and Picture centre the text on clockX; Glance and Split start it at clockX.
  bool clockCentred = true;
  float clockX = 0.0F;
  // Top of the clock block: clockLines lines, each clockSize high.
  float clockY = 0.0F;
  float clockSize = 80.0F;
  int clockLines = 1;
  [[nodiscard]] float clockHeight() const noexcept { return clockSize * static_cast<float>(clockLines); }
  // Date line (title-3), 8 above the clock, or 8 below it in label_2 (Minimal). Its text is centred in the box, or
  // starts where it starts, like the clock. Picture: where the picture leaves it readable, in title-2.
  AuthRect date;
  bool dateSecondary = false;
  // Picture: the ink that reads on the date's own part of the picture, and a soft dark halo, this opaque, where that
  // part is busy.
  bool dateDark = false;
  float dateHalo = 0.0F;
  // Greeting box: 24 under the clock (Minimal: under the date), centred on clockX or starting there like the clock.
  // Empty = none.
  AuthRect greeting;
  // The logo's A, 24 above the date (Minimal: above the clock), centred on clockX or starting there like the clock.
  // Empty = none.
  AuthRect logo;
  // Centered: widget row, media (bottom slot) card, then the chips row. Glance: card column. Split: widget row (cards).
  // Empty = no slot.
  AuthRect widgets;
  AuthRect media;
  AuthRect chips;
  AuthRect cards;
  // Auth column: avatar + name show unless Minimal; the capsule is the fixed anchor of the column.
  bool account = true;
  // Picture: the avatar stands in the capsule, and the column shows only while the user unlocks or it has something to
  // say. Then what else stands there at rest (media, chips, greeting) makes room.
  bool columnRests = false;
  // Picture: the shade behind the column, clear at its top and `footShade` black from the name down.
  AuthRect foot;
  float footShade = 0.0F;
  float columnCx = 0.0F;
  AuthRect capsule;
  // Picture: the capsule with the name over it and the hint under it; empty in the other layouts.
  AuthRect field;
  // Bottom of the reason or call card: 32 above the avatar (or the capsule in Minimal).
  float cardBottom = 0.0F;
  // Glance: the auth sheet behind the column (thick glass, r 28); empty in the other layouts.
  AuthRect sheet;
  // Glance: "Press any key or look at the camera to unlock", centred, 72 from the bottom (top of the line).
  float glanceHintY = 0.0F;
  bool chrome = true;
  AuthRect sessionButton;
};

[[nodiscard]] AuthPlacement placeAuth(const AuthPlacementInput& in) noexcept;
// Avatar, name, password and hint, or the sheet they stand on.
[[nodiscard]] AuthRect accountArea(const AuthPlacement& place, float scale) noexcept;

// The band of the output that the digits of the Picture layout keep to: above the field, and above a reason card.
struct AuthClockBand {
  float top = 0.0F;
  float bottom = 0.0F;
};
// The black behind the column of the Picture layout: a light shade, and as much more as its texts need for 4.5:1 over
// `screen`, the undimmed picture's grid. The picture above stays as it is.
[[nodiscard]] float
pictureFootShade(const AuthPlacement& place, const LumaGrid& screen, float sw, float sh, float scale) noexcept;
[[nodiscard]] AuthClockBand pictureClockBand(float sh, float scale, bool reasonCard) noexcept;

// What shows of a placement, for its dim. The dim goes by these slots, not by their strings, so it holds still while a
// text changes.
struct AuthDimSlots {
  float scale = 1.0F;
  // The unlock state: Glance shows the sheet with the column, and its clock, date and cards recede.
  bool unlocked = false;
  // The clock's digits are drawn as glass: they need no dim, and the date takes the glass's ink.
  bool glassClock = false;
  bool greeting = false;
  // The hint line counts at rest: it holds text, or an unlock method's hint can show there. Unlocked it always counts.
  bool restHint = false;
  bool ownerMessage = false;
  // The reason card above the account.
  bool reasonCard = false;
  // A ringing call's card: its height at scale 1, its bottom at AuthPlacement::cardBottom; 0 = none.
  float callCard = 0.0F;
  // The status island.
  bool status = false;
  // Text may stand anywhere (the Free layout's widgets): the whole screen counts.
  bool anywhere = false;
};

// A text over the dimmed wallpaper: the picture's sRGB grey behind it, its ink, and the fill between the two (alpha 0 =
// none).
struct AuthBackdropText {
  float grey = 0.0F;
  Color ink;
  Color fill;
  // The contrast the ink needs; 0 = that of body text.
  float contrast = 0.0F;
};

// The cells of `screen` under `area` of an sw x sh output, one at least; `right` and `bottom` are past the last.
struct AuthCells {
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;
};
[[nodiscard]] AuthCells authCellsUnder(const LumaGrid& screen, const AuthRect& area, float sw, float sh);

// The grey that `tenths` of `area` are no brighter than, on an sw x sh output; by default where its brightest tenth
// starts.
[[nodiscard]] float
authBackdropGrey(const LumaGrid& screen, const AuthRect& area, float sw, float sh, std::size_t tenths = 9);

// Whether the text reads at its contrast over the undimmed picture.
[[nodiscard]] bool authBackdropHolds(const AuthBackdropText& text) noexcept;

// The black over the wallpaper (rulebook 9.15): `dim`, raised only until every text holds 4.5:1, at most 0.85. No black
// helps dark ink.
[[nodiscard]] float authBackdropDim(float dim, std::span<const AuthBackdropText> texts) noexcept;

// The same for the texts of `place` on an sw x sh output, over `screen`: the undimmed picture's grid over that output.
// An empty grid (unknown picture) keeps `dim`.
[[nodiscard]] float authBackdropDim(
    float dim, const AuthPlacement& place, const AuthDimSlots& slots, const LumaGrid& screen, float sw, float sh
);
