#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <xkbcommon/xkbcommon.h>

namespace andromeda {

  // A key and the modifiers its level needs.
  struct TypedKey {
    uint32_t keycode = 0; // evdev
    xkb_mod_mask_t mods = 0;
    bool operator==(const TypedKey&) const = default;
  };

  // Keys typed under one keymap.
  struct TypedRun {
    std::string keymap; // empty: the keyboard's own, in the planned layout
    std::vector<TypedKey> keys;
  };

  struct TypingPlan {
    std::vector<TypedRun> runs;
    std::vector<char32_t> dropped;
  };

  // The key that yields `keysym` in `layout`, at the lowest level that Shift and the level shifts reach.
  [[nodiscard]] std::optional<TypedKey>
  keyForKeysym(xkb_keymap* keymap, xkb_layout_index_t layout, xkb_keysym_t keysym);

  // The characters of UTF-8 text.
  [[nodiscard]] size_t characterCount(std::string_view text);

  // How to type the UTF-8 `text` as key presses. When the layout lacks a character, the whole text goes through
  // temporary keymaps that hold its characters; without `replaceKeymap` that character is dropped instead.
  [[nodiscard]] TypingPlan
  planTyping(xkb_keymap* keymap, xkb_layout_index_t layout, std::string_view text, bool replaceKeymap);

} // namespace andromeda
