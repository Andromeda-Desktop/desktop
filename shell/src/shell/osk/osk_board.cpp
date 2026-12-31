#include "shell/osk/osk_board.h"

#include "design_tokens.h"
#include "tokens/osk.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <limits>
#include <linux/input-event-codes.h>
#include <span>

namespace {

  // A tap this far outside the outermost keys still counts for them.
  constexpr float kReach = 8.0F;

  // The measures of one design in one look. A unit is one letter key with its gap.
  struct Measures {
    float unit = 0.0F;
    float gap = 0.0F;
    float keyH = 0.0F;
    float keyRadius = 0.0F;
    float padding = 0.0F;
    // Above the first row: the handle, or the padding of a Deck that stays where it is.
    float head = 0.0F;
    float radius = 0.0F;
    // A row of letters, in units.
    float columns = 0.0F;

    [[nodiscard]] float width(float units) const { return units * unit - gap + 2.0F * padding; }
    [[nodiscard]] float height(float rows) const { return head + rows * (keyH + gap) - gap + padding; }
  };

  Measures measures(OskDesign design, OskLook look, OskPlace place = OskPlace::App) {
    const bool deck = design == OskDesign::Deck;
    Measures out;
    switch (look) {
    case OskLook::Soft:
      out = {
          .unit = deck ? Tokens::componentOskSoftDeckUnit : Tokens::componentOskSoftPocketUnit,
          .gap = Tokens::componentOskSoftGap,
          .keyH = Tokens::componentOskSoftKey,
          .keyRadius = Tokens::componentOskSoftKeyRadius,
          .padding = deck ? Tokens::componentOskSoftDeckPadding : Tokens::componentOskSoftPocketPadding,
          .radius = Tokens::componentOskSoftRadius,
          .columns = deck ? 15.0F : 10.0F,
      };
      break;
    case OskLook::Dots: {
      const float key = deck ? Tokens::componentOskDotsDeckKey : Tokens::componentOskDotsPocketKey;
      const float unit = deck ? Tokens::componentOskDotsDeckUnit : Tokens::componentOskDotsPocketUnit;
      out = {
          .unit = unit,
          .gap = unit - key,
          .keyH = key,
          .keyRadius = key * 0.5F,
          .padding = deck ? Tokens::componentOskDotsDeckPadding : Tokens::componentOskDotsPocketPadding,
          .columns = deck ? 14.0F : 10.0F,
      };
      // The case's corner runs around the round key in it.
      out.radius = out.padding + out.keyRadius;
      break;
    }
    }
    out.head = deck && place != OskPlace::App ? out.padding : Tokens::componentOskHead;
    return out;
  }

  struct Cell {
    float units = 1.0F;
    OskKey key;
  };

  OskKey letter(std::uint32_t code) { return {.code = code}; }

  OskKey named(std::uint32_t code, std::string_view text) {
    return {.kind = OskKeyKind::Modifier, .code = code, .text = text};
  }

  OskKey pictured(std::uint32_t code, std::string_view glyph) {
    return {.kind = OskKeyKind::Modifier, .code = code, .glyph = glyph};
  }

  OskKey act(OskAction action, std::string_view glyph, std::string_view text = {}) {
    return {.kind = OskKeyKind::Modifier, .action = action, .glyph = glyph, .text = text};
  }

  // On the lock and login screens it goes on, in an app it is a line's end.
  OskKey enter(OskPlace place) {
    return pictured(KEY_ENTER, place == OskPlace::App ? "corner-down-left" : "arrow-right");
  }

  OskKey shiftKey() { return act(OskAction::Shift, "andromeda-key-shift"); }
  OskKey backspaceKey() { return pictured(KEY_BACKSPACE, "andromeda-key-backspace"); }
  OskKey spaceKey() { return {.kind = OskKeyKind::Space, .code = KEY_SPACE}; }

  float unitsOf(std::span<const Cell> cells) {
    float units = 0.0F;
    for (const Cell& cell : cells) {
      units += cell.units;
    }
    return units;
  }

  class Rows {
  public:
    Rows(OskBoard& board, const Measures& measures) : m_board(board), m_measures(measures), m_y(measures.head) {}

    // `centred`: a shorter row sits in the middle; otherwise it starts at the left.
    void row(std::span<const Cell> cells, bool centred = true) {
      const Measures& m = m_measures;
      float x = centred ? (m_board.w - (unitsOf(cells) * m.unit - m.gap)) * 0.5F : m.padding;
      for (const Cell& cell : cells) {
        OskKey key = cell.key;
        key.x = x;
        key.y = m_y;
        key.w = cell.units * m.unit - m.gap;
        key.h = m.keyH;
        key.radius = m.keyRadius;
        m_board.keys.push_back(key);
        x += cell.units * m.unit;
      }
      m_y += m.keyH + m.gap;
    }

  private:
    OskBoard& m_board;
    const Measures& m_measures;
    float m_y;
  };

  void letters(std::vector<Cell>& out, std::uint32_t from, std::uint32_t to) {
    for (std::uint32_t code = from; code <= to; ++code) {
      out.push_back({1.0F, letter(code)});
    }
  }

  // The handle that moves the keyboard: the top of the case, `width` of it in the middle.
  void handle(OskBoard& board, const Measures& m, float width) {
    board.keys.push_back({
        .x = (board.w - width) * 0.5F,
        .w = width,
        .h = m.head,
        .kind = OskKeyKind::Modifier,
        .action = OskAction::Move,
    });
  }

  // Deck's: all of its top drags it, but for the corners.
  void deckHead(OskBoard& board, const Measures& m) { handle(board, m, board.w - 2.0F * m.radius); }

  // Pocket's top: the handle, and the x that hides it.
  void pocketHead(OskBoard& board, const Measures& m) {
    constexpr float kHandle = 120.0F;
    constexpr float kMark = 36.0F;
    handle(board, m, kHandle);
    board.keys.push_back({
        .x = board.w - m.padding - kMark,
        .w = kMark,
        .h = m.head,
        .kind = OskKeyKind::Mark,
        .action = OskAction::Hide,
        .glyph = "x",
    });
  }

  // The row above Deck's letters. Fn brings the function keys, and the key left of 1 where Esc is.
  std::vector<Cell> digits(const OskBoardInput& in, float backspace) {
    static constexpr std::array<std::string_view, 12> kNames{"F1", "F2", "F3", "F4",  "F5",  "F6",
                                                             "F7", "F8", "F9", "F10", "F11", "F12"};
    const bool app = in.place == OskPlace::App;
    std::vector<Cell> cells{{1.0F, app && !in.function ? named(KEY_ESC, "Esc") : letter(KEY_GRAVE)}};
    if (app && in.function) {
      for (std::size_t i = 0; i < kNames.size(); ++i) {
        // F11 and F12 do not follow F10 in evdev.
        const std::uint32_t code = i < 10 ? KEY_F1 + static_cast<std::uint32_t>(i) : i == 10 ? KEY_F11 : KEY_F12;
        cells.push_back({1.0F, named(code, kNames[i])});
      }
    } else {
      letters(cells, KEY_1, KEY_EQUAL);
    }
    cells.push_back({backspace, in.function ? named(KEY_DELETE, "Del") : backspaceKey()});
    return cells;
  }

  OskBoard deck(const OskBoardInput& in) {
    const Measures m = measures(OskDesign::Deck, in.look, in.place);
    const bool app = in.place == OskPlace::App;
    const bool dots = in.look == OskLook::Dots;
    OskBoard board{
        .w = m.width(m.columns),
        .h = m.height(5.0F),
        .radius = m.radius,
        .roomW = m.width(m.columns),
        .roomH = m.height(5.0F),
        .keys = {},
    };
    board.keys.reserve(72);
    if (app) {
      deckHead(board, m);
    }
    Rows rows(board, m);
    std::vector<Cell> cells = digits(in, dots ? 1.0F : 2.0F);
    rows.row(cells);

    cells = {{dots ? 1.0F : 1.5F, pictured(KEY_TAB, "andromeda-key-tab")}};
    letters(cells, KEY_Q, KEY_P);
    letters(cells, KEY_LEFTBRACE, KEY_RIGHTBRACE);
    cells.push_back({dots ? 1.0F : 1.5F, letter(KEY_BACKSLASH)});
    rows.row(cells);

    cells = {{dots ? 1.0F : 1.75F, act(OskAction::Caps, "andromeda-key-caps-off")}};
    letters(cells, KEY_A, KEY_APOSTROPHE);
    cells.push_back({dots ? 2.0F : 2.25F, enter(in.place)});
    rows.row(cells);

    const Cell hide{1.0F, act(OskAction::Hide, "chevron-down")};
    const Cell up{1.0F, pictured(KEY_UP, "arrow-up")};
    cells = {{dots ? 2.0F : 2.25F, shiftKey()}};
    letters(cells, KEY_Z, KEY_SLASH);
    if (dots) {
      cells.push_back(up);
      cells.push_back(hide);
    } else {
      cells.push_back({2.75F, shiftKey()});
    }
    rows.row(cells);

    cells = {{1.0F, act(OskAction::Function, {}, "Fn")}};
    std::vector<Cell> after;
    if (app) {
      cells.push_back({1.0F, act(OskAction::Ctrl, {}, "Ctrl")});
      cells.push_back({1.0F, act(OskAction::Super, "layout-grid")});
      cells.push_back({1.0F, act(OskAction::Alt, {}, "Alt")});
      if (in.languages) {
        after.push_back({1.0F, act(OskAction::Language, "world")});
      }
      after.push_back({1.0F, act(OskAction::Emoji, "mood-smile")});
    } else if (in.languages) {
      // It says which language the password is typed in.
      OskKey language = act(OskAction::Language, "world");
      language.named = true;
      cells.push_back({2.0F, language});
    }
    if (!dots) {
      after.push_back(hide);
    }
    after.push_back({1.0F, in.function ? named(KEY_HOME, "Home") : pictured(KEY_LEFT, "arrow-left")});
    if (!dots) {
      after.push_back(up);
    }
    after.push_back({1.0F, pictured(KEY_DOWN, "arrow-down")});
    after.push_back({1.0F, in.function ? named(KEY_END, "End") : pictured(KEY_RIGHT, "arrow-right")});
    cells.push_back({m.columns - unitsOf(cells) - unitsOf(after), spaceKey()});
    std::ranges::copy(after, std::back_inserter(cells));
    rows.row(cells);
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
    const Measures m = measures(OskDesign::Pocket, in.look);
    const bool app = in.place == OskPlace::App;
    const bool symbols = in.page == OskPage::Symbols;
    // Over apps the symbols page has a row more, for the keys that Deck has around its letters.
    const float rowsMost = app ? 5.0F : 4.0F;
    OskBoard board{
        .w = m.width(m.columns),
        .h = m.height(symbols ? rowsMost : 4.0F),
        .radius = m.radius,
        .roomW = m.width(m.columns),
        .roomH = m.height(rowsMost),
        .keys = {},
    };
    board.keys.reserve(48);
    pocketHead(board, m);

    Rows rows(board, m);
    std::vector<Cell> cells;
    if (symbols && app) {
      cells = {
          {1.5F, named(KEY_ESC, "Esc")},
          {1.5F, pictured(KEY_TAB, "andromeda-key-tab")},
          {1.5F, act(OskAction::Ctrl, {}, "Ctrl")},
          {1.5F, act(OskAction::Alt, {}, "Alt")},
          {1.0F, pictured(KEY_LEFT, "arrow-left")},
          {1.0F, pictured(KEY_UP, "arrow-up")},
          {1.0F, pictured(KEY_DOWN, "arrow-down")},
          {1.0F, pictured(KEY_RIGHT, "arrow-right")},
      };
      rows.row(cells);
      cells.clear();
    }
    if (symbols) {
      cells = symbolRow(0);
    } else {
      letters(cells, KEY_Q, KEY_P);
    }
    rows.row(cells);

    cells.clear();
    if (symbols) {
      cells = symbolRow(1);
    } else {
      letters(cells, KEY_A, KEY_L);
      if (in.wide) {
        cells.push_back({1.0F, letter(KEY_SLASH)});
      }
    }
    rows.row(cells);

    cells = {{1.5F, shiftKey()}};
    if (symbols) {
      std::ranges::copy(symbolRow(2), std::back_inserter(cells));
    } else {
      letters(cells, KEY_Z, KEY_M);
    }
    cells.push_back({1.5F, backspaceKey()});
    rows.row(cells);

    cells = {{1.5F, act(OskAction::Symbols, {}, symbols ? "abc" : "123")}};
    if (in.languages) {
      cells.push_back({1.0F, act(OskAction::Language, "world")});
    }
    if (app) {
      cells.push_back({1.0F, act(OskAction::Emoji, "mood-smile")});
    }
    const std::array<Cell, 2> after{{{1.0F, letter(KEY_DOT)}, {1.5F, enter(in.place)}}};
    cells.push_back({m.columns - unitsOf(cells) - unitsOf(after), spaceKey()});
    std::ranges::copy(after, std::back_inserter(cells));
    rows.row(cells);
    return board;
  }

  // A number, phone or PIN field: four by four in the height of the letters, over apps only.
  OskBoard keypad(const OskBoardInput& in) {
    const bool deckSize = in.design == OskDesign::Deck;
    const bool phone = in.page == OskPage::Phone;
    const bool pin = in.page == OskPage::Pin;
    const OskBoard whole = deckSize ? deck({.design = in.design, .look = in.look})
                                    : pocket({.design = in.design, .look = in.look});
    Measures m = measures(in.design, in.look);
    m.columns = 4.0F;
    m.keyH = (whole.h - m.head - m.padding - 3.0F * m.gap) / 4.0F;
    switch (in.look) {
    case OskLook::Soft:
      m.unit = deckSize ? Tokens::componentOskSoftPadDeckUnit : Tokens::componentOskSoftPadPocketUnit;
      break;
    case OskLook::Dots:
      m.unit = m.keyH + m.gap;
      m.keyRadius = m.keyH * 0.5F;
      break;
    }
    OskBoard board{
        .w = m.width(m.columns),
        .h = whole.h,
        .radius = m.radius,
        .roomW = whole.roomW,
        .roomH = whole.roomH,
        .keys = {},
    };
    board.keys.reserve(20);
    if (deckSize) {
      deckHead(board, m);
    } else {
      pocketHead(board, m);
    }

    Rows rows(board, m);
    const auto sign = [](char32_t character, std::string_view text = {}) {
      return Cell{1.0F, {.character = character, .text = text}};
    };
    std::vector<Cell> cells{sign(U'1'), sign(U'2'), sign(U'3'), {1.0F, backspaceKey()}};
    rows.row(cells);

    // A PIN has no signs: the place beside 6 stays empty, so the digits keep their columns.
    cells = {sign(U'4'), sign(U'5'), sign(U'6')};
    if (!pin) {
      cells.push_back(phone ? sign(U'+') : sign(U'-', "\u2212"));
    }
    rows.row(cells, false);

    // Pocket has its x beside the handle, so the hide key's place types.
    const Cell last = deckSize ? Cell{1.0F, act(OskAction::Hide, "chevron-down")}
        : phone                ? sign(U'*')
                               : Cell{1.0F, pictured(KEY_TAB, "andromeda-key-tab")};
    cells = {sign(U'7'), sign(U'8'), sign(U'9'), last};
    rows.row(cells);

    cells = {{1.0F, act(OskAction::Symbols, {}, "ABC")}, sign(U'0')};
    if (!pin) {
      cells.push_back(sign(phone ? U'#' : in.decimal));
    }
    cells.push_back({pin ? 2.0F : 1.0F, enter(in.place)});
    rows.row(cells);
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
