#include "shell/osk/osk_board.h"

#include "design_tokens.h"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <limits>
#include <linux/input-event-codes.h>
#include <span>

namespace {

  constexpr const float& kGap = Tokens::spaceP4;
  constexpr float kKeyH = 48.0F;
  // A tap this far outside the outermost keys still counts for them.
  constexpr float kReach = 8.0F;

  constexpr const float& kDeckUnit = Tokens::componentOskDeckUnit;
  constexpr const float& kDeckPad = Tokens::componentOskDeckPadding;
  constexpr const float& kDeckWidth = Tokens::componentOskDeckWidth;
  // Pocket's row of shortcuts on Backlit.
  constexpr float kChipTop = 10.0F;
  constexpr float kChipH = 32.0F;

  float pocketUnit(bool clear) { return clear ? 52.0F : 54.0F; }
  float pocketSide(bool clear) { return clear ? 16.0F : 10.0F; }
  float pocketWidth(bool clear) { return 10.0F * pocketUnit(clear) - kGap + 2.0F * pocketSide(clear); }

  struct Cell {
    float units = 1.0F;
    OskKey key;
  };

  OskKey letter(std::uint32_t code, bool stacked = false) { return {.code = code, .stacked = stacked}; }

  OskKey named(std::uint32_t code, std::string_view text, OskAlign align = OskAlign::Center) {
    return {.kind = OskKeyKind::Modifier, .align = align, .code = code, .text = text};
  }

  OskKey pictured(std::uint32_t code, std::string_view glyph, OskAlign align = OskAlign::Center) {
    return {.kind = OskKeyKind::Modifier, .align = align, .code = code, .glyph = glyph};
  }

  OskKey act(OskAction action, std::string_view glyph, std::string_view text = {}, OskAlign align = OskAlign::Center) {
    return {.kind = OskKeyKind::Modifier, .align = align, .action = action, .glyph = glyph, .text = text};
  }

  OskKey enter(OskPlace place, bool wide) {
    if (place == OskPlace::App) {
      return {
          .kind = OskKeyKind::Modifier,
          .align = wide ? OskAlign::Right : OskAlign::Center,
          .code = KEY_ENTER,
          .glyph = "corner-down-left",
          .text = wide ? std::string_view("Enter") : std::string_view(),
      };
    }
    return {
        .kind = OskKeyKind::Go,
        .align = wide ? OskAlign::Right : OskAlign::Center,
        .code = KEY_ENTER,
        .glyph = "arrow-right",
        .label = !wide                ? std::string_view()
            : place == OskPlace::Lock ? std::string_view("osk.unlock")
                                      : std::string_view("osk.sign-in"),
    };
  }

  class Rows {
  public:
    Rows(OskBoard& board, float unit, float top, float radius)
        : m_board(board), m_unit(unit), m_y(top), m_radius(radius) {}

    // `centred`: the row sits in the middle of the keyboard; otherwise it starts at `left`.
    void row(std::span<const Cell> cells, float left, bool centred, float height = kKeyH) {
      float x = left;
      if (centred) {
        float units = 0.0F;
        for (const Cell& cell : cells) {
          units += cell.units;
        }
        x = (m_board.w - (units * m_unit - kGap)) * 0.5F;
      }
      for (const Cell& cell : cells) {
        OskKey key = cell.key;
        key.x = x;
        key.y = m_y;
        key.w = cell.units * m_unit - kGap;
        key.h = height;
        key.radius = m_radius;
        m_board.keys.push_back(key);
        x += cell.units * m_unit;
      }
      m_y += height + kGap;
    }
    void space(float height) { m_y += height; }

  private:
    OskBoard& m_board;
    float m_unit;
    float m_y;
    float m_radius;
  };

  void letters(std::vector<Cell>& out, std::uint32_t from, std::uint32_t to, bool stacked = false) {
    for (std::uint32_t code = from; code <= to; ++code) {
      out.push_back({1.0F, letter(code, stacked)});
    }
  }

  // A key of the row above Pocket's letters; returns where the next one starts.
  float chip(OskBoard& board, float x, float w, OskKey key) {
    key.x = x;
    key.y = kChipTop;
    key.w = w;
    key.h = kChipH;
    key.radius = Tokens::componentOskKeyRadius;
    board.keys.push_back(key);
    return x + w + kGap;
  }

  // Pocket's handle, which moves the keyboard.
  void handle(OskBoard& board, float x, float y, float w, float h) {
    board.keys.push_back({.x = x, .y = y, .w = w, .h = h, .kind = OskKeyKind::Modifier, .action = OskAction::Move});
  }

  OskBoard deck(const OskBoardInput& in) {
    constexpr const float& kUnit = kDeckUnit;
    constexpr const float& kPad = kDeckPad;
    constexpr float kFnH = 32.0F;
    constexpr const float& kFnRadius = Tokens::componentOskKeyRadius;
    constexpr const float& kRadius = Tokens::componentOskKeyRadiusSoft;
    const bool app = in.place == OskPlace::App;
    OskBoard board{
        .w = kDeckWidth,
        .h = (app ? kFnH + 2.0F * kGap : 0.0F) + 5.0F * (kKeyH + kGap) - kGap + 2.0F * kPad,
        .radius = Tokens::componentOskDeckRadius,
        .room = kDeckWidth,
        .keys = {},
    };
    board.keys.reserve(80);
    float top = kPad;
    if (app) {
      static constexpr std::array<std::string_view, 12> kNames{"F1", "F2", "F3", "F4",  "F5",  "F6",
                                                               "F7", "F8", "F9", "F10", "F11", "F12"};
      Rows fn(board, kUnit, top, kFnRadius);
      std::vector<Cell> cells{{1.5F, named(KEY_ESC, "Esc", OskAlign::Left)}};
      for (std::size_t i = 0; i < kNames.size(); ++i) {
        // F11 and F12 do not follow F10 in evdev.
        const std::uint32_t code = i < 10 ? KEY_F1 + static_cast<std::uint32_t>(i) : i == 10 ? KEY_F11 : KEY_F12;
        cells.push_back({1.0F, {.kind = OskKeyKind::Function, .code = code, .text = kNames[i]}});
      }
      cells.push_back({1.5F, named(KEY_DELETE, "Del", OskAlign::Right)});
      fn.row(cells, kPad, false, kFnH);
      top += kFnH + 2.0F * kGap;
    }
    Rows rows(board, kUnit, top, kRadius);
    std::vector<Cell> cells;

    cells = {{1.0F, letter(KEY_GRAVE, true)}};
    letters(cells, KEY_1, KEY_EQUAL, true);
    cells.push_back({2.0F, pictured(KEY_BACKSPACE, "backspace", OskAlign::Right)});
    rows.row(cells, kPad, false);

    cells = {{1.5F, named(KEY_TAB, "Tab", OskAlign::Left)}};
    letters(cells, KEY_Q, KEY_P);
    letters(cells, KEY_LEFTBRACE, KEY_RIGHTBRACE, true);
    cells.push_back({1.5F, letter(KEY_BACKSLASH, true)});
    rows.row(cells, kPad, false);

    cells = {{1.75F, act(OskAction::Caps, {}, "Caps", OskAlign::Left)}};
    letters(cells, KEY_A, KEY_L);
    letters(cells, KEY_SEMICOLON, KEY_APOSTROPHE, true);
    cells.push_back({2.25F, enter(in.place, true)});
    rows.row(cells, kPad, false);

    cells = {{2.0F, act(OskAction::Shift, "andromeda-key-shift", "Shift", OskAlign::Left)}};
    letters(cells, KEY_Z, KEY_M);
    letters(cells, KEY_COMMA, KEY_SLASH, true);
    cells.push_back({1.0F, named(KEY_HOME, "Home")});
    cells.push_back({1.0F, pictured(KEY_UP, "arrow-up")});
    cells.push_back({1.0F, named(KEY_END, "End")});
    rows.row(cells, kPad, false);

    const OskKey space{.kind = OskKeyKind::Space, .code = KEY_SPACE};
    if (app) {
      cells = {
          {1.25F, act(OskAction::Ctrl, {}, "Ctrl", OskAlign::Left)},
          {1.0F, act(OskAction::Super, "layout-grid")},
          {1.25F, act(OskAction::Alt, {}, "Alt", OskAlign::Left)},
          {in.languages ? 5.5F : 6.5F, space},
      };
      if (in.languages) {
        cells.push_back({1.0F, act(OskAction::Language, "world")});
      }
      cells.push_back({1.0F, act(OskAction::Emoji, "mood-smile")});
    } else if (in.languages) {
      // Its label is the layout's own name, so it reads which language the password is typed in.
      cells = {{2.0F, act(OskAction::Language, "world", {}, OskAlign::Left)}, {9.0F, space}};
    } else {
      cells = {{11.0F, space}};
    }
    cells.push_back({1.0F, act(OskAction::Hide, "chevron-down")});
    cells.push_back({1.0F, pictured(KEY_LEFT, "arrow-left")});
    cells.push_back({1.0F, pictured(KEY_DOWN, "arrow-down")});
    cells.push_back({1.0F, pictured(KEY_RIGHT, "arrow-right")});
    rows.row(cells, kPad, false);
    return board;
  }

  constexpr std::array<std::u32string_view, 3> kSymbolRows{U"1234567890", U"@#$_&-+()/", U"*\"':;!?"};

  std::vector<Cell> symbolRow(std::size_t index) {
    std::vector<Cell> cells;
    for (const char32_t character : kSymbolRows[index]) {
      cells.push_back({1.0F, {.character = character}});
    }
    return cells;
  }

  OskBoard pocket(const OskBoardInput& in) {
    const bool clear = in.look == OskLook::Clear;
    const bool app = in.place == OskPlace::App;
    const bool symbols = in.page == OskPage::Symbols;
    const float unit = pocketUnit(clear);
    const float pad = pocketSide(clear);
    const float radius = clear ? kKeyH * 0.5F : 12.0F;
    const float head = clear ? 22.0F : 46.0F;
    OskBoard board{
        .w = pocketWidth(clear),
        .h = head + 4.0F * (kKeyH + kGap) - kGap + pad,
        .radius = clear ? Tokens::componentOskPocketClearRadius : Tokens::componentOskPocketRadius,
        .room = pocketWidth(clear),
        .keys = {},
    };
    board.keys.reserve(48);

    // The top row: shortcuts on Backlit, and the handle that moves the keyboard on both.
    float handleX = board.w * 0.5F - 60.0F;
    float handleW = 120.0F;
    if (!clear) {
      float right = board.w - pad - kChipH;
      chip(board, right, kChipH, act(OskAction::Hide, "x"));
      if (app) {
        float x = pad;
        x = chip(board, x, 46.0F, named(KEY_ESC, "Esc"));
        x = chip(board, x, 46.0F, named(KEY_TAB, "Tab"));
        x = chip(board, x, 48.0F, act(OskAction::Ctrl, {}, "Ctrl"));
        x = chip(board, x, 46.0F, act(OskAction::Alt, {}, "Alt"));
        right -= 4.0F * 40.0F;
        float at = right;
        at = chip(board, at, 36.0F, pictured(KEY_LEFT, "arrow-left"));
        at = chip(board, at, 36.0F, pictured(KEY_UP, "arrow-up"));
        at = chip(board, at, 36.0F, pictured(KEY_DOWN, "arrow-down"));
        chip(board, at, 36.0F, pictured(KEY_RIGHT, "arrow-right"));
        handleX = x;
        handleW = right - kGap - x;
      }
      handle(board, handleX, kChipTop, handleW, kChipH);
    } else {
      handle(board, handleX, 0.0F, handleW, head);
    }

    Rows rows(board, unit, head, radius);
    std::vector<Cell> cells;
    if (symbols) {
      cells = symbolRow(0);
    } else {
      letters(cells, KEY_Q, KEY_P);
    }
    rows.row(cells, 0.0F, true);

    cells.clear();
    if (symbols) {
      cells = symbolRow(1);
    } else {
      letters(cells, KEY_A, KEY_L);
      if (in.wide) {
        cells.push_back({1.0F, letter(KEY_SLASH)});
      }
    }
    rows.row(cells, 0.0F, true);

    cells = {{1.5F, act(OskAction::Shift, "andromeda-key-shift")}};
    if (symbols) {
      std::ranges::copy(symbolRow(2), std::back_inserter(cells));
    } else {
      letters(cells, KEY_Z, KEY_M);
    }
    cells.push_back({1.5F, pictured(KEY_BACKSPACE, "backspace")});
    rows.row(cells, 0.0F, true);

    const OskKey space{.kind = OskKeyKind::Space, .code = KEY_SPACE};
    const std::string_view page = symbols ? "abc" : "123";
    float used = 0.0F;
    cells.clear();
    if (clear) {
      cells.push_back({1.0F, act(OskAction::Symbols, {}, page)});
      cells.push_back(app ? Cell{1.0F, act(OskAction::Ctrl, {}, "Ctrl")} : Cell{1.0F, {.character = U'-'}});
      used = 6.0F - 0.5F;
    } else {
      cells.push_back({1.5F, act(OskAction::Symbols, {}, page)});
      used = 4.0F;
    }
    if (in.languages) {
      cells.push_back({1.0F, act(OskAction::Language, "world")});
      used += 1.0F;
    }
    cells.push_back({10.0F - used, space});
    cells.push_back({1.0F, letter(KEY_DOT)});
    if (clear) {
      cells.push_back({1.0F, act(OskAction::Hide, "chevron-down")});
    }
    cells.push_back({1.5F, enter(in.place, false)});
    rows.row(cells, 0.0F, true);
    return board;
  }

  // A number, phone or PIN field: four by four, over apps only.
  OskBoard keypad(const OskBoardInput& in) {
    const bool deckSize = in.design == OskDesign::Deck;
    const bool clear = !deckSize && in.look == OskLook::Clear;
    const bool backlit = !deckSize && !clear;
    const bool phone = in.page == OskPage::Phone;
    const bool pin = in.page == OskPage::Pin;
    const float unit = deckSize ? 124.0F : 84.0F;
    const float keyH = deckSize ? 71.0F : kKeyH;
    const float side = clear ? 16.0F : 12.0F;
    const float head = deckSize ? kDeckPad : clear ? 22.0F : 46.0F;
    const float foot = deckSize ? kDeckPad : clear ? 16.0F : 10.0F;
    OskBoard board{
        .w = 4.0F * unit - kGap + 2.0F * side,
        .h = head + 4.0F * (keyH + kGap) - kGap + foot,
        .radius = deckSize ? Tokens::componentOskDeckRadius
            : clear        ? Tokens::componentOskPocketClearRadius
                           : Tokens::componentOskPocketRadius,
        .room = deckSize ? kDeckWidth : pocketWidth(clear),
        .keys = {},
    };
    board.keys.reserve(20);
    if (backlit) {
      const float x = chip(board, kChipTop, 46.0F, named(KEY_ESC, "Esc"));
      const float left = chip(board, x, 46.0F, named(KEY_TAB, "Tab"));
      const float close = board.w - kChipTop - kChipH;
      chip(board, close, kChipH, act(OskAction::Hide, "x"));
      // Centred between the chips.
      handle(board, left, kChipTop, board.w - 2.0F * left, kChipH);
    } else if (clear) {
      handle(board, board.w * 0.5F - 60.0F, 0.0F, 120.0F, head);
    }

    Rows rows(board, unit, head, clear ? keyH * 0.5F : Tokens::componentOskKeyRadiusSoft);
    const auto sign = [](char32_t character, std::string_view text = {}) {
      return Cell{1.0F, {.character = character, .text = text}};
    };
    // A row without its fourth or third key shares the width among the ones it has.
    const auto put = [&](std::vector<Cell> cells) {
      for (Cell& cell : cells) {
        cell.units = 4.0F / static_cast<float>(cells.size());
      }
      rows.row(cells, 0.0F, true, keyH);
    };

    put({sign(U'1'), sign(U'2'), sign(U'3'), {1.0F, pictured(KEY_BACKSPACE, "backspace")}});

    std::vector<Cell> cells{sign(U'4'), sign(U'5'), sign(U'6')};
    if (!pin) {
      cells.push_back(phone ? sign(U'+') : sign(U'-', "\u2212"));
    }
    put(std::move(cells));

    // Pocket Backlit has its x in the head, so the hide key's place types.
    const Cell last = !backlit ? Cell{1.0F, act(OskAction::Hide, "chevron-down")}
        : phone                ? sign(U'*')
                               : Cell{1.0F, named(KEY_TAB, "Tab")};
    put({sign(U'7'), sign(U'8'), sign(U'9'), last});

    cells = {{1.0F, act(OskAction::Symbols, {}, "ABC")}, sign(U'0')};
    if (!pin) {
      cells.push_back(sign(phone ? U'#' : in.decimal));
    }
    cells.push_back({1.0F, enter(in.place, false)});
    put(std::move(cells));
    return board;
  }

} // namespace

OskPage oskPageFor(std::uint32_t purpose) noexcept {
  switch (purpose) {
  case 2: // digits
  case 3: // number
    return OskPage::Number;
  case 4:
    return OskPage::Phone;
  case 9:
    return OskPage::Pin;
  default:
    return OskPage::Letters;
  }
}

bool oskPad(OskPage page) noexcept {
  switch (page) {
  case OskPage::Number:
  case OskPage::Phone:
  case OskPage::Pin:
    return true;
  case OskPage::Letters:
  case OskPage::Symbols:
    break;
  }
  return false;
}

OskBoard oskBoard(const OskBoardInput& in) {
  if (in.place == OskPlace::App && oskPad(in.page)) {
    return keypad(in);
  }
  return in.design == OskDesign::Deck ? deck(in) : pocket(in);
}

int oskKeyAt(const OskBoard& board, float x, float y) noexcept {
  if (x < 0.0F || y < 0.0F || x >= board.w || y >= board.h) {
    return -1;
  }
  int best = -1;
  float bestDistance = std::numeric_limits<float>::max();
  for (std::size_t i = 0; i < board.keys.size(); ++i) {
    const OskKey& key = board.keys[i];
    const float dx = std::max({key.x - x, 0.0F, x - (key.x + key.w)});
    const float dy = std::max({key.y - y, 0.0F, y - (key.y + key.h)});
    const float distance = std::max(dx, dy);
    if (distance < bestDistance) {
      bestDistance = distance;
      best = static_cast<int>(i);
    }
  }
  return bestDistance <= kReach ? best : -1;
}
