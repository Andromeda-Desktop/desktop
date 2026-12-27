#include "input/caps_lock.h"

#include "check.h"

#include <array>
#include <cstdlib>
#include <linux/input-event-codes.h>
#include <string>
#include <utility>
#include <vector>
#include <xkbcommon/xkbcommon.h>

using namespace andromeda;

namespace {

  constexpr bool kDown = true;
  constexpr bool kUp = false;
  using Keys = std::vector<std::pair<uint32_t, bool>>;

  // Fast typing: each key goes down before the one before it comes up.
  const Keys kFastHello{
      {KEY_CAPSLOCK, kDown}, {KEY_CAPSLOCK, kUp}, {KEY_H, kDown}, {KEY_CAPSLOCK, kDown}, {KEY_H, kUp},
      {KEY_E, kDown},        {KEY_CAPSLOCK, kUp}, {KEY_E, kUp},   {KEY_L, kDown},        {KEY_L, kUp},
      {KEY_L, kDown},        {KEY_L, kUp},        {KEY_O, kDown}, {KEY_O, kUp},
  };

  struct Keyboard {
    xkb_context* context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    xkb_keymap* made = nullptr;
    xkb_keymap* keymap = nullptr;
    xkb_state* state = nullptr;

    Keyboard(const char* layout, const char* options) {
      const xkb_rule_names names{
          .rules = nullptr, .model = nullptr, .layout = layout, .variant = nullptr, .options = options
      };
      made = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
      keymap = releaseCapsLockOnPress(xkb_keymap_ref(made));
      state = xkb_state_new(keymap);
    }
    ~Keyboard() {
      xkb_state_unref(state);
      xkb_keymap_unref(keymap);
      xkb_keymap_unref(made);
      xkb_context_unref(context);
    }
    Keyboard(const Keyboard&) = delete;
    Keyboard& operator=(const Keyboard&) = delete;

    std::string type(const Keys& keys) {
      std::string text;
      for (const auto& [key, down] : keys) {
        if (down) {
          std::array<char, 8> letter{};
          xkb_state_key_get_utf8(state, key + 8, letter.data(), letter.size());
          text += letter.data();
        }
        xkb_state_update_key(state, key + 8, down ? XKB_KEY_DOWN : XKB_KEY_UP);
      }
      return text;
    }
    [[nodiscard]] bool locked() const {
      return xkb_state_mod_name_is_active(state, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_LOCKED) > 0;
    }
  };

  std::string clientText(xkb_keymap* keymap) {
    char* text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
    std::string copy = text != nullptr ? text : "";
    std::free(text);
    return copy;
  }

} // namespace

ANDROMEDA_TEST(fastTypingGivesOneCapital) {
  for (const char* layout : {"us", "de", "us,np"}) {
    Keyboard keyboard(layout, nullptr);
    CHECK_EQ(keyboard.type(kFastHello), "Hello");
    CHECK(!keyboard.locked());
  }
}

ANDROMEDA_TEST(slowTypingAndHoldingStayAsTheyWere) {
  Keyboard keyboard("us", nullptr);
  CHECK_EQ(keyboard.type({{KEY_CAPSLOCK, kDown}, {KEY_CAPSLOCK, kUp}, {KEY_A, kDown}, {KEY_A, kUp}}), "A");
  CHECK(keyboard.locked());
  CHECK_EQ(keyboard.type({{KEY_CAPSLOCK, kDown}, {KEY_CAPSLOCK, kUp}, {KEY_A, kDown}, {KEY_A, kUp}}), "a");
  CHECK(!keyboard.locked());
  // Held while it turns on: capitals from the first letter, and still on after it.
  CHECK_EQ(keyboard.type({{KEY_CAPSLOCK, kDown}, {KEY_A, kDown}, {KEY_A, kUp}, {KEY_CAPSLOCK, kUp}}), "A");
  CHECK(keyboard.locked());
}

ANDROMEDA_TEST(clientsGetTheKeymapTheyHad) {
  for (const char* options :
       {static_cast<const char*>(nullptr), "caps:escape_shifted_capslock", "shift:both_capslock", "caps:shiftlock",
        "caps:ctrl_modifier", "caps:escape", "caps:swapescape"}) {
    const Keyboard keyboard("us,np", options);
    CHECK(clientText(keyboard.keymap) == clientText(keyboard.made));
  }
}

ANDROMEDA_TEST(aCapsKeyThatIsNoCapsLockKeepsItsUse) {
  for (const char* options : {"caps:escape", "caps:ctrl_modifier", "ctrl:nocaps", "caps:none", "compose:caps"}) {
    const Keyboard keyboard("us", options);
    CHECK(keyboard.keymap == keyboard.made);
  }
}

ANDROMEDA_TEST(shiftLockOnTheCapsKeyLetsGoToo) {
  Keyboard keyboard("us", "caps:shiftlock");
  CHECK_EQ(keyboard.type(kFastHello), "Hello");
}

int main() { return RUN_TESTS(); }
