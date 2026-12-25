#include "input/text_typing.h"

#include "check.h"

#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <vector>

using andromeda::planTyping;
using andromeda::TypedKey;
using andromeda::TypingPlan;

namespace {

  using Keymap = std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)>;

  xkb_context* context() {
    static xkb_context* shared = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    return shared;
  }

  Keymap layouts(const char* names) {
    const xkb_rule_names rules{.rules = "evdev", .model = "pc105", .layout = names, .variant = "", .options = ""};
    return {xkb_keymap_new_from_names(context(), &rules, XKB_KEYMAP_COMPILE_NO_FLAGS), &xkb_keymap_unref};
  }

  // What a client reads from the plan: each key pressed with only its modifiers, under its run's keymap.
  std::string typed(xkb_keymap* own, xkb_layout_index_t layout, const TypingPlan& plan) {
    std::string out;
    // A temporary keymap stands on its own: a client needs no layout files to read it.
    static xkb_context* bare = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES);
    for (const auto& run : plan.runs) {
      const bool temporary = !run.keymap.empty();
      Keymap compiled{
          temporary ? xkb_keymap_new_from_string(
                          bare, run.keymap.c_str(), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS
                      )
                    : xkb_keymap_ref(own),
          &xkb_keymap_unref
      };
      CHECK(compiled != nullptr);
      if (compiled == nullptr) {
        return out;
      }
      const std::unique_ptr<xkb_state, decltype(&xkb_state_unref)> state(
          xkb_state_new(compiled.get()), &xkb_state_unref
      );
      for (const TypedKey& key : run.keys) {
        xkb_state_update_mask(state.get(), key.mods, 0, 0, 0, 0, temporary ? 0 : layout);
        char utf8[8] = {};
        xkb_state_key_get_utf8(state.get(), key.keycode + 8, utf8, sizeof(utf8));
        out += utf8;
      }
    }
    return out;
  }

  std::string utf8(uint32_t codepoint) {
    char out[8] = {};
    xkb_keysym_to_utf8(xkb_utf32_to_keysym(codepoint), out, sizeof(out));
    return out;
  }

  // Enter arrives as a carriage return.
  constexpr const char* kMixed = "Hi, \"You\"! 2+2=4 {a_b}\tend\n";
  constexpr const char* kMixedRead = "Hi, \"You\"! 2+2=4 {a_b}\tend\r";

} // namespace

ANDROMEDA_TEST(charactersOfTheLayoutAreTypedOnItWithTheModifiersTheirLevelNeeds) {
  const Keymap us = layouts("us");
  const TypingPlan plan = planTyping(us.get(), 0, kMixed, true);
  CHECK_EQ(plan.runs.size(), 1U);
  CHECK(plan.runs.front().keymap.empty());
  CHECK(plan.dropped.empty());
  CHECK_EQ(typed(us.get(), 0, plan), std::string(kMixedRead));

  // AltGr levels: @ and € on a German keyboard.
  const Keymap de = layouts("de");
  const TypingPlan german = planTyping(de.get(), 0, "Zürich @ 5 € ~", true);
  CHECK_EQ(german.runs.size(), 1U);
  CHECK(german.runs.front().keymap.empty());
  CHECK_EQ(typed(de.get(), 0, german), std::string("Zürich @ 5 € ~"));
}

ANDROMEDA_TEST(spaceAndEnterAreTypedOnASecondLayoutToo) {
  const Keymap both = layouts("us,ru");
  const TypingPlan plan = planTyping(both.get(), 1, "да нет\n", true);
  CHECK(plan.dropped.empty());
  CHECK_EQ(plan.runs.size(), 1U);
  CHECK(plan.runs.front().keymap.empty());
  CHECK_EQ(typed(both.get(), 1, plan), std::string("да нет\r"));
}

ANDROMEDA_TEST(aCharacterTheLayoutLacksPutsTheWholeTextOnATemporaryKeymap) {
  const Keymap us = layouts("us");
  const std::string text = "Héllo, Привет ☺ 😀 日本\n";
  const TypingPlan plan = planTyping(us.get(), 0, text, true);
  CHECK_EQ(plan.runs.size(), 1U);
  CHECK(!plan.runs.front().keymap.empty());
  CHECK(plan.dropped.empty());
  CHECK_EQ(typed(us.get(), 0, plan), std::string("Héllo, Привет ☺ 😀 日本\r"));
}

ANDROMEDA_TEST(moreDifferentCharactersThanAKeymapHoldsTakeFurtherKeymaps) {
  const Keymap us = layouts("us");
  std::string text;
  for (uint32_t codepoint = 0x4E00; codepoint < 0x4E00 + 500; ++codepoint) {
    text += utf8(codepoint);
    text += codepoint % 7 == 0 ? " " : "";
  }
  const TypingPlan plan = planTyping(us.get(), 0, text + text, true);
  CHECK(plan.runs.size() > 1);
  CHECK(plan.runs.size() <= 7);
  CHECK(plan.dropped.empty());
  CHECK_EQ(typed(us.get(), 0, plan), text + text);
}

ANDROMEDA_TEST(withoutReplacingTheKeymapOnlyTheLackingCharactersAreDropped) {
  const Keymap us = layouts("us");
  const TypingPlan plan = planTyping(us.get(), 0, "Caf\xc3\xa9 2!", false);
  CHECK(plan.dropped == (std::vector<char32_t>{U'é'}));
  CHECK_EQ(plan.runs.size(), 1U);
  CHECK(plan.runs.front().keymap.empty());
  CHECK_EQ(typed(us.get(), 0, plan), std::string("Caf 2!"));
}

int main() { return RUN_TESTS(); }
