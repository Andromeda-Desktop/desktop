#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <xkbcommon/xkbcommon.h>

struct wlr_keyboard_key_event;

namespace andromeda {

  class Keyboard;

  // Where keys go in, for the parts below KeyDispatch: a keyboard reports its own, the shell service types.
  class KeyEntry {
  public:
    virtual void key(Keyboard& keyboard, wlr_keyboard_key_event& event) = 0;
    virtual void modifiers(Keyboard& keyboard) = 0;
    // The device is gone. Destroys `keyboard`.
    virtual void removed(Keyboard& keyboard) = 0;

    // Runs a key through the stages after the bindings, as dsk_shell_v1 key needs. The key is the one in the
    // current layout whose lowest level yields `keysym`; a key above the base level carries its level's modifiers.
    // Returns its evdev keycode, or nullopt when the keymap has no such key or an input-capture session owns the
    // keyboard.
    virtual std::optional<uint32_t> injectKeysym(Keyboard& keyboard, xkb_keysym_t keysym, uint32_t state) = 0;
    // Same entry for a known evdev keycode. A modifier key also updates the seat modifier state.
    virtual void injectKeycode(Keyboard& keyboard, uint32_t keycode, uint32_t state) = 0;
    // Types finished text into the focused window as key presses, as dsk_shell_v1 insert_text needs without a text
    // input. Held and locked modifiers do not reach it. Returns how many characters it could not type.
    virtual size_t typeText(Keyboard& keyboard, std::string_view text) = 0;

  protected:
    ~KeyEntry() = default;
  };

} // namespace andromeda
