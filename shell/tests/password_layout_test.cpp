#include "compositors/password_layout.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <optional>
#include <string>
#include <vector>

namespace {

  struct Keyboard {
    std::optional<KeyboardLayoutState> state;
    std::vector<std::string> set;

    std::optional<KeyboardLayoutState> keyboardLayoutState() const { return state; }
    bool setKeyboardLayout(const std::string& name) {
      set.push_back(name);
      for (int i = 0; i < static_cast<int>(state->names.size()); ++i) {
        if (state->names[static_cast<std::size_t>(i)] == name) {
          state->currentIndex = i;
        }
      }
      return true;
    }
  };

  using Names = std::vector<std::string>;

} // namespace

TEST_MAIN(password_layout) {
  {
    Keyboard keyboard{
        .state = KeyboardLayoutState{.names = {"English", "Nepali"}, .currentIndex = 1, .passwordIndex = 0}, .set = {}
    };
    PasswordLayout layout(keyboard);
    layout.use();
    layout.use();
    TEST_CHECK(keyboard.set == Names{"English"});
    layout.restore();
    layout.restore();
    TEST_CHECK((keyboard.set == Names{"English", "Nepali"}));
  }
  {
    // A layout that the person picked while the prompt was open stays.
    Keyboard keyboard{
        .state = KeyboardLayoutState{.names = {"English", "Nepali", "German"}, .currentIndex = 1, .passwordIndex = 0}, .set = {}
    };
    PasswordLayout layout(keyboard);
    layout.use();
    keyboard.state->currentIndex = 2;
    layout.restore();
    TEST_CHECK(keyboard.set == Names{"English"});
  }
  {
    // Nothing to change: a Latin layout, a compositor that does not say, no keyboard.
    for (const auto& state : std::vector<std::optional<KeyboardLayoutState>>{
             KeyboardLayoutState{.names = {"English", "Nepali"}, .currentIndex = 0, .passwordIndex = 0},
             KeyboardLayoutState{.names = {"English", "Nepali"}, .currentIndex = 1, .passwordIndex = -1},
             std::nullopt,
         }) {
      Keyboard keyboard{.state = state, .set = {}};
      PasswordLayout layout(keyboard);
      layout.use();
      layout.restore();
      TEST_CHECK(keyboard.set.empty());
    }
  }
  return 0;
}
