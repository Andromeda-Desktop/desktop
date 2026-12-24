#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

// The on-screen keyboard's shapes. Deck is a full keyboard at the bottom of the screen; Pocket is a small one that
// moves. Both draw as Backlit (light through the gaps) or Clear (raised glass keys).
enum class OskDesign : std::uint8_t { Deck, Pocket };
enum class OskLook : std::uint8_t { Backlit, Clear };
// Login and Lock take a password: no function or shortcut keys, and the Enter key says what it does.
enum class OskPlace : std::uint8_t { App, Lock, Login };

// What a key does when it types no character of its own.
enum class OskAction : std::uint8_t { None, Shift, Caps, Ctrl, Alt, Super, Language, Symbols, Emoji, Hide, Move };

enum class OskKeyKind : std::uint8_t {
  Letter, // types a character
  Space,
  Modifier, // Tab, Shift, arrows: darker, small label
  Function, // F1 to F12
  Go,       // Unlock, Sign In
};

enum class OskAlign : std::uint8_t { Center, Left, Right };

struct OskKey {
  // At scale 1, from the keyboard's top left corner.
  float x = 0.0F;
  float y = 0.0F;
  float w = 0.0F;
  float h = 0.0F;
  float radius = 0.0F;
  OskKeyKind kind = OskKeyKind::Letter;
  OskAlign align = OskAlign::Center;
  OskAction action = OskAction::None;
  // Its evdev code; 0 for an action or a symbol.
  std::uint32_t code = 0;
  // A key of the symbols page types this character.
  char32_t character = 0;
  // Shows the shifted symbol above the plain one.
  bool stacked = false;
  // A fixed legend; empty for a key that shows what it types.
  std::string_view glyph;
  std::string_view text;
  // An i18n key, for a legend in words.
  std::string_view label;
};

struct OskBoard {
  float w = 0.0F;
  float h = 0.0F;
  float radius = 0.0F;
  std::vector<OskKey> keys;
};

struct OskBoardInput {
  OskDesign design = OskDesign::Deck;
  OskLook look = OskLook::Backlit;
  OskPlace place = OskPlace::App;
  // Pocket shows digits and signs in place of the letters.
  bool symbols = false;
  // Pocket: a layout with letters on the key right of L (Nepali) gets that key.
  bool wide = false;
  // More than one layout: the globe key shows.
  bool languages = false;
};

[[nodiscard]] OskBoard oskBoard(const OskBoardInput& in);

// The key at a point of the keyboard, or -1. The gap between two keys belongs to the nearer one, so a tap between
// them is never lost.
[[nodiscard]] int oskKeyAt(const OskBoard& board, float x, float y) noexcept;
