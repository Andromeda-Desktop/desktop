#include "input/caps_lock.h"

#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <xkbcommon/xkbcommon.h>

namespace andromeda {

  namespace {

    struct Free {
      void operator()(char* text) const { std::free(text); }
    };
    using Text = std::unique_ptr<char, Free>;

    // Every occurrence, in the interpretation of a key symbol or in the actions of a single key.
    bool addToAction(std::string& text, std::string_view action) {
      constexpr std::string_view kOnPress = ",unlockOnPress";
      bool found = false;
      for (std::size_t at = text.find(action); at != std::string::npos; at = text.find(action, at)) {
        text.insert(at + action.size() - 1, kOnPress);
        at += action.size() + kOnPress.size();
        found = true;
      }
      return found;
    }

  } // namespace

  xkb_keymap* releaseCapsLockOnPress(xkb_keymap* keymap) {
    if (keymap == nullptr) {
      return nullptr;
    }
    // The parameter is one of the V2 text format, and there is no other way to give it to a keymap made from names.
    const Text before(xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1));
    if (before == nullptr) {
      return keymap;
    }
    std::string text = before.get();
    const bool caps = addToAction(text, "LockMods(modifiers=Lock)");
    const bool shift = addToAction(text, "LockMods(modifiers=Shift)"); // caps:shiftlock
    if (!caps && !shift) {
      return keymap;
    }
    xkb_context* context = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES);
    if (context == nullptr) {
      return keymap;
    }
    // Each time a client gets the keymap as V1 text, the library would say that the parameter is left out.
    xkb_context_set_log_level(context, XKB_LOG_LEVEL_CRITICAL);
    xkb_keymap* released =
        xkb_keymap_new_from_string(context, text.c_str(), XKB_KEYMAP_FORMAT_TEXT_V2, XKB_KEYMAP_COMPILE_NO_FLAGS);
    xkb_context_unref(context);
    const Text after(released != nullptr ? xkb_keymap_get_as_string(released, XKB_KEYMAP_FORMAT_TEXT_V1) : nullptr);
    if (after == nullptr || std::string_view(after.get()) != before.get()) {
      xkb_keymap_unref(released);
      return keymap;
    }
    xkb_keymap_unref(keymap);
    return released;
  }

} // namespace andromeda
