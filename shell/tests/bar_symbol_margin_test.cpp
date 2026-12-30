#include "shell/bar/bar_symbol_margin.h"

#include "render/text/glyph_ink.h"
#include "render/text/glyph_registry.h"
#include "tests/test_main.h"

#include <cmath>
#include <cstdio>

namespace {

  int failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  }

  bool near(float a, float b) { return std::abs(a - b) < 0.02F; }

} // namespace

TEST_MAIN(bar_symbol_margin) {
  using namespace bar_symbol_margin;

  // Whole device pixels, and never less than nothing.
  auto blankAt = blank(16.0F, {.size = 16.0F, .left = 3.7F, .right = 12.3F}, 1.0F);
  expect(near(blankAt.left, 3.0F) && near(blankAt.right, 3.0F), "the blank at 1x is not whole pixels");
  blankAt = blank(16.0F, {.size = 16.0F, .left = 3.7F, .right = 12.3F}, 2.0F);
  expect(near(blankAt.left, 3.5F) && near(blankAt.right, 3.5F), "the blank at 2x is not whole device pixels");
  blankAt = blank(24.0F, {.size = 16.0F, .left = 1.0F, .right = 15.0F}, 1.0F);
  expect(near(blankAt.left, 5.0F) && near(blankAt.right, 5.0F), "the cell around a symbol is not counted");
  blankAt = blank(16.0F, {.size = 16.0F, .left = 2.0F, .right = 15.0F}, 1.0F);
  expect(near(blankAt.left, 2.0F) && near(blankAt.right, 1.0F), "a lopsided symbol was taken as centred");
  blankAt = blank(16.0F, {.size = 16.0F, .left = -1.0F, .right = 18.0F}, 1.0F);
  expect(near(blankAt.left, 0.0F) && near(blankAt.right, 0.0F), "a symbol wider than its box grew the place");

  expect(symbolOf("island_network") == symbolOf("network"), "the island name has another symbol");
  // The lane names launcher_button and control_center_button are widgets of these types.
  expect(symbolOf("launcher") == "" && symbolOf("control-center") == "", "the launcher and Control Center keep their boxes");
  expect(!symbolOf("tray").has_value() && !symbolOf("island_battery").has_value(), "a widget with words was trimmed");

  // Our own symbols say where they are drawn: a Bluetooth rune is narrow, the wireless fan nearly fills its square.
  const auto rune = glyph_ink::symbolSides(GlyphRegistry::lookup("bluetooth"));
  const auto fan = glyph_ink::symbolSides(GlyphRegistry::lookup("wifi"));
  expect(rune.has_value() && fan.has_value(), "the status symbols are not in our own set");
  if (rune.has_value() && fan.has_value()) {
    expect(rune->right - rune->left < 0.7F, "the Bluetooth rune measures as its whole square");
    expect(fan->right - fan->left > 0.75F, "the wireless fan measures too narrow");
  }

  if (failures == 0) {
    std::puts("bar_symbol_margin: ok");
  }
  return failures == 0 ? 0 : 1;
}
