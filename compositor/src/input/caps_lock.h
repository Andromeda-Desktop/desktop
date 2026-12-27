#pragma once

struct xkb_keymap;

namespace andromeda {

  // The keymap with a Caps Lock that lets go when it is pressed, not when the key comes up, so that fast typing gives
  // "Hello" and not "HEllo". Keys that are no Caps Lock, such as a Caps key turned into Ctrl or Escape, stay as they
  // are, and so does the text that clients get, as they take the locks from the compositor.
  // Takes the reference it is given and returns one: to the new keymap, or to the same where it has no Caps Lock.
  [[nodiscard]] xkb_keymap* releaseCapsLockOnPress(xkb_keymap* keymap);

} // namespace andromeda
