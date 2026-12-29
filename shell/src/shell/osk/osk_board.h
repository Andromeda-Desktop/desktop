#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

// The on-screen keyboard's shapes. Deck is a full keyboard at the bottom of the screen; Pocket is a small one that
// moves. Both draw as Soft (rounded keys) or Dots (round keys, on Deck in straight columns).
enum class OskDesign : std::uint8_t { Deck, Pocket };
enum class OskLook : std::uint8_t { Soft, Dots };
// Login and Lock take a password: no function or shortcut keys.
enum class OskPlace : std::uint8_t { App, Lock, Login };

// What the keys show: the letters, Pocket's digits and signs, or the pad of a number, phone or PIN field.
enum class OskPage : std::uint8_t { Letters, Symbols, Number, Phone, Pin };

// The page a text field asks for, by its text-input-v3 content_purpose.
[[nodiscard]] OskPage oskPageFor(std::uint32_t purpose) noexcept;
// Four by four big keys in place of the letters.
[[nodiscard]] bool oskPad(OskPage page) noexcept;

// What a key does when it types no character of its own.
enum class OskAction : std::uint8_t {
  None,
  Shift,
  Caps,
  Ctrl,
  Alt,
  Super,
  Function, // Deck's Fn: F1 to F12, the key left of 1, Del, Home and End
  Language,
  Symbols,
  Emoji,
  Hide,
  Move,
};

enum class OskKeyKind : std::uint8_t {
  Letter, // types a character
  Space,
  Modifier, // Tab, Shift, arrows, F1 to F12: quieter, small label
  Go,       // Enter: filled with the accent
  Mark,     // Pocket's x beside its handle: no key around it
};

struct OskKey {
  // At scale 1, from the keyboard's top left corner.
  float x = 0.0F;
  float y = 0.0F;
  float w = 0.0F;
  float h = 0.0F;
  float radius = 0.0F;
  OskKeyKind kind = OskKeyKind::Letter;
  OskAction action = OskAction::None;
  // Its evdev code; 0 for an action or a symbol.
  std::uint32_t code = 0;
  // A key of the symbols page or a pad types this character.
  char32_t character = 0;
  // The globe with the layout's own name beside it.
  bool named = false;
  // A fixed legend; empty for a key that shows what it types.
  std::string_view glyph;
  std::string_view text;
};

struct OskBoard {
  float w = 0.0F;
  float h = 0.0F;
  float radius = 0.0F;
  // The width and height that hold every page of the design: each draws at the scale that fits them, centred at the
  // bottom of its room.
  float roomW = 0.0F;
  float roomH = 0.0F;
  std::vector<OskKey> keys;
};

struct OskBoardInput {
  OskDesign design = OskDesign::Deck;
  OskLook look = OskLook::Soft;
  OskPlace place = OskPlace::App;
  // Symbols is Pocket's; the pads show over apps only.
  OskPage page = OskPage::Letters;
  // Pocket: a layout with letters on the key right of L (Nepali) gets that key.
  bool wide = false;
  // More than one layout: the globe key shows.
  bool languages = false;
  // Fn is on. The keys keep their places and change what they do.
  bool function = false;
  // The decimal sign of the user's locale, on the Number pad.
  char32_t decimal = U'.';
};

[[nodiscard]] OskBoard oskBoard(const OskBoardInput& in);

// The key at a point of the keyboard, or -1. The gap between two keys belongs to the nearer one, so a tap between
// them is never lost.
[[nodiscard]] int oskKeyAt(const OskBoard& board, float x, float y) noexcept;
