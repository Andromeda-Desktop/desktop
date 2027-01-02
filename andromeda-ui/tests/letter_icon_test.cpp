#include "render/core/image_file_loader.h"
#include "tests/test_main.h"
#include "ui/letter_icon.h"

#include <cstdio>
#include <string>

TEST_MAIN(letter_icon) {
  int failed = 0;
  const auto check = [&failed](const char* what, bool good) {
    if (!good) {
      std::fprintf(stderr, "letter_icon: %s\n", what);
      ++failed;
    }
  };
  const auto letter = [&](const char* name, const char* want) {
    if (const std::string got = letter_icon::letterOf(name); got != want) {
      std::fprintf(stderr, "letter_icon: \"%s\" shows \"%s\", want \"%s\"\n", name, got.c_str(), want);
      ++failed;
    }
  };
  letter("TeXdoctk", "T");
  letter("mutt", "M");
  letter("2048", "2");
  letter("  (beta) Player", "B");
  letter("élan", "É");
  letter("e\xCC\x81lan", "E\xCC\x81"); // the accent as a mark of its own
  letter("नेपाली पात्रो", "ने");
  letter("क्षितिज", "क्षि");
  letter("日本", "日");
  letter("🎮 Game", "G");
  letter("🎮", "");
  letter("--", "");
  letter("org.example.Zebra", "Z");
  letter("St. Louis v1.2", "S");
  letter("", "");
  letter("\xFF\xFEok", "O"); // not text at all

  check("one app has one color", letter_icon::colorOf("TeXdoctk") == letter_icon::colorOf("texdoctk"));
  check("two apps with one letter differ here", letter_icon::colorOf("TeXdoctk") != letter_icon::colorOf("TkInfo"));
  check("an id looks like its name", letter_icon::source("org.example.Zebra") == letter_icon::source("Zebra"));
  check("no letter, no icon", letter_icon::source("🎮").empty() && letter_icon::svg("--").empty());

  const std::string source = letter_icon::source("TeXdoctk");
  check("the icon is an image source", source.starts_with("data:image/svg+xml;base64,"));
  check("the same name gives the same icon", letter_icon::source("TeXdoctk") == source);
  check("a letter of another script is drawn or left out", letter_icon::source("नेपाली") != source);
  // White on the letter's stem, color beside it, clear in the corner.
  const auto image = loadImageFile(source, 64);
  check("it can be drawn", image.has_value() && image->width == 64);
  if (image.has_value()) {
    const auto at = [&](int x, int y, int channel) { return image->rgba.at(static_cast<std::size_t>(((y * 64) + x) * 4 + channel)); };
    check("the letter is white", at(32, 34, 0) > 220 && at(32, 34, 1) > 220 && at(32, 34, 2) > 220);
    check("the key has a color", at(15, 34, 3) == 255 && at(15, 34, 1) < 200);
    check("the corner is clear", at(0, 0, 3) == 0);
  }
  return failed;
}
