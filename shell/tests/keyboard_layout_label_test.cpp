#include "shell/keyboard_layout_label.h"
#include "tests/test_main.h"

#include <print>
#include <string>

namespace {

  bool g_ok = true;

  void expect(bool condition, const std::string& message) {
    if (!condition) {
      std::println(stderr, "keyboard_layout_label_test: FAIL: {}", message);
      g_ok = false;
    }
  }

} // namespace

TEST_MAIN(keyboard_layout_label) {
  expect(
      formatKeyboardLayoutLabel("German", KeyboardLayoutDisplayMode::Short) == "DE",
      "German layout did not use its short code"
  );
  expect(
      formatKeyboardLayoutLabel("English (US)", KeyboardLayoutDisplayMode::Full) == "English (US)",
      "full formatting changed the layout name"
  );
  expect(
      formatKeyboardLayoutLabel("English (UK, Macintosh)", KeyboardLayoutDisplayMode::Short) == "GB",
      "UK Macintosh layout was identified as another English layout"
  );
  expect(
      formatKeyboardLayoutLabel("English (UK)", KeyboardLayoutDisplayMode::Short) == "GB",
      "basic UK layout did not use the canonical GB code"
  );
  expect(
      formatKeyboardLayoutLabel("English (UK, Macintosh)", KeyboardLayoutDisplayMode::Full)
          == "English (UK, Macintosh)",
      "full formatting changed the UK Macintosh XKB name"
  );
  expect(
      formatKeyboardLayoutLabel("English (Macintosh, ABC, ANSI)", KeyboardLayoutDisplayMode::Short) == "US",
      "US Macintosh layout was not preserved"
  );
  expect(
      formatKeyboardLayoutLabel("Nepali", KeyboardLayoutDisplayMode::Short) == "NP",
      "Nepali layout did not use its short code"
  );
  expect(
      formatKeyboardLayoutLabel("unknown layout", KeyboardLayoutDisplayMode::Short) == "--",
      "unknown short layout did not use the unknown marker"
  );

  return g_ok ? 0 : 1;
}
